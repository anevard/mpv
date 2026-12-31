/*
 * This file is part of mpv.
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * mpv is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with mpv.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <string.h>

#include <libavcodec/bsf.h>

#include "aml_bitstream.h"
#include "common/av_common.h"
#include "common/common.h"
#include "common/msg.h"
#include "demux/packet.h"
#include "demux/stheader.h"
#include "mpv_talloc.h"

// Larger than any picture of these formats, so a larger packet is damaged.
#define MAX_PACKET (64 << 20)

// The chip reads some data ahead: so many bytes behind a film's last picture
// make sure that it gets all of that one.
#define STUFFING 4096

#define HEVC_DOVI 62    // Dolby Vision's metadata
#define HEVC_LAYER 63   // and its enhancement layer

// The lists of unit types end with 0.
struct format {
    const char *codec;      // mpv's name
    const char *filter;     // FFmpeg's filter that puts start codes for length fields
    int shift;              // where the type is in a unit's first byte
    uint8_t mask;
    uint8_t headers[4];     // the parameter sets, needed before the first picture
    uint8_t removed[4];     // what the chip must not get
    uint8_t picture;        // the type of a picture that can come without its start code
    bool keeps_last;        // the chip gives the last picture out only when another follows
};

static const struct format formats[] = {
    {"mpeg2video", "null", .mask = 0xff, .headers = {0xb3}},
    {"h264", "h264_mp4toannexb", .mask = 0x1f, .headers = {7, 8}},
    {"hevc", "hevc_mp4toannexb", .shift = 1, .mask = 0x3f, .headers = {32, 33, 34},
     // 36 is the end of a sequence: where the parts of a Blu-ray film join, it
     // stops the chip for about a second. 62 and 63 are Dolby Vision's metadata
     // and enhancement layer: without them the film plays as its HDR10 base.
     // They stay if asked for.
     .removed = {36, 62, 63}},
    {"vc1", "null", .mask = 0xff, .headers = {0x0f, 0x0e}, .picture = 0x0d,
     .keeps_last = true},
};

struct aml_bitstream {
    struct mp_log *log;
    const struct format *format;
    enum aml_keep keep;
    AVBSFContext *filter;
    AVPacket *borrowed;     // mpv's packet in FFmpeg's form; owns nothing
    AVPacket *packet;       // what goes into the filter and comes out of it
    bstr out;
    bstr key;               // the last result that begins with the headers, if keeps_last
    bool first;             // nothing was given out since open or reset
    bool damage_seen;
};

// Return where the next unit begins: at its start code 00 00 01, or at a zero
// byte before that. Return data.len if there is none.
static size_t find_unit(bstr data, size_t from)
{
    size_t pos = from;
    while (pos + 3 <= data.len) {
        const uint8_t *p = data.start + pos;
        if (p[2] > 1) {
            pos += 3;
        } else if (p[1]) {
            pos += 2;
        } else if (p[0] || !p[2]) {
            pos += 1;
        } else {
            return pos > from && !p[-1] ? pos - 1 : pos;
        }
    }
    return data.len;
}

// Cut the next unit that is not empty, with its start code, off the data.
static bool take_unit(const struct format *format, bstr *data, bstr *unit, int *type)
{
    size_t start = find_unit(*data, 0);
    while (start < data->len) {
        size_t content = start + (data->start[start + 2] ? 3 : 4);
        size_t end = find_unit(*data, content);
        if (content < end) {
            *unit = bstr_splice(*data, start, end);
            *type = data->start[content] >> format->shift & format->mask;
            *data = bstr_cut(*data, end);
            return true;
        }
        start = end;
    }
    return false;
}

static bool has_headers(const struct format *format, bstr data)
{
    bool all = true;
    for (const uint8_t *wanted = format->headers; *wanted; wanted++) {
        bstr rest = data, unit;
        int type = 0;
        while (type != *wanted && take_unit(format, &rest, &unit, &type)) {}
        all &= type == *wanted;
    }
    return all;
}

static bool begins_with_headers(const struct format *format, bstr data)
{
    bstr unit;
    int type;
    return take_unit(format, &data, &unit, &type) && type == format->headers[0];
}

static bool begins_with_start_code(bstr data)
{
    size_t zeros = 0;
    while (zeros < data.len && !data.start[zeros])
        zeros++;
    return zeros >= 2 && zeros < data.len && data.start[zeros] == 1;
}

static void add_units(struct aml_bitstream *b, bstr data)
{
    bstr unit;
    int type;
    while (take_unit(b->format, &data, &unit, &type)) {
        bool removed = false;
        for (const uint8_t *t = b->format->removed; *t; t++)
            removed |= type == *t;
        bool kept = (b->keep >= AML_KEEP_METADATA && type == HEVC_DOVI) ||
                    (b->keep >= AML_KEEP_LAYER && type == HEVC_LAYER);
        if (!removed || kept)
            bstr_xappend(b, &b->out, unit);
    }
}

// A packet that has start codes already comes out of the filter as it is.
static bstr put_start_codes(struct aml_bitstream *b, struct demux_packet *packet)
{
    av_packet_unref(b->packet);
    mp_set_av_packet(b->borrowed, packet, NULL);
    // The filter keeps what it gets, so it needs a reference or a copy of its own.
    if (av_packet_ref(b->packet, b->borrowed) < 0 ||
        av_bsf_send_packet(b->filter, b->packet) < 0 ||
        av_bsf_receive_packet(b->filter, b->packet) < 0)
        return (bstr){0};
    return (bstr){b->packet->data, b->packet->size};
}

static int open_filter(struct aml_bitstream *b, const struct mp_codec_params *codec)
{
    const AVBitStreamFilter *filter = av_bsf_get_by_name(b->format->filter);
    if (!filter)
        return AVERROR_BSF_NOT_FOUND;
    int err = av_bsf_alloc(filter, &b->filter);
    if (err < 0)
        return err;
    AVCodecParameters *params = mp_codec_params_to_av(codec);
    err = params ? avcodec_parameters_copy(b->filter->par_in, params) : AVERROR(ENOMEM);
    avcodec_parameters_free(&params);
    return err < 0 ? err : av_bsf_init(b->filter);
}

struct aml_bitstream *aml_bitstream_open(struct mp_log *log,
                                         const struct mp_codec_params *codec,
                                         enum aml_keep keep)
{
    const char *name = codec->codec ? codec->codec : "unknown";
    const struct format *format = NULL;
    for (int n = 0; n < MP_ARRAY_SIZE(formats); n++) {
        if (strcmp(formats[n].codec, name) == 0)
            format = &formats[n];
    }
    if (!format) {
        mp_err(log, "The video format '%s' is not supported on this device.\n", name);
        return NULL;
    }

    struct aml_bitstream *b = talloc_zero(NULL, struct aml_bitstream);
    b->log = log;
    b->format = format;
    b->keep = keep;
    b->first = true;
    b->borrowed = av_packet_alloc();
    b->packet = av_packet_alloc();
    int err = b->borrowed && b->packet ? open_filter(b, codec) : AVERROR(ENOMEM);
    if (err < 0) {
        MP_ERR(b, "Cannot use the film's %s header: %s\n", name, av_err2str(err));
        aml_bitstream_close(b);
        return NULL;
    }
    return b;
}

bstr aml_bitstream_convert(struct aml_bitstream *b, struct demux_packet *packet)
{
    b->out.len = 0;
    // Nothing to convert, but no damage either.
    if (!packet->len)
        return b->out;

    bstr data = {packet->buffer, packet->len};
    if (data.len <= MAX_PACKET)
        data = put_start_codes(b, packet);
    bool bare = b->format->picture && data.len && !begins_with_start_code(data);
    if (data.len > MAX_PACKET || (!bare && find_unit(data, 0) == data.len)) {
        MP_MSG(b, b->damage_seen ? MSGL_V : MSGL_WARN, "A damaged packet is left out.\n");
        b->damage_seen = true;
        return b->out;
    }

    if (b->first && !has_headers(b->format, data)) {
        const AVCodecParameters *params = b->filter->par_out;
        add_units(b, (bstr){params->extradata, params->extradata_size});
    }
    size_t headers = b->out.len;
    if (bare) {
        bstr_xappend(b, &b->out, (bstr){(uint8_t[]){0, 0, 1, b->format->picture}, 4});
        bstr_xappend(b, &b->out, data);
    } else {
        add_units(b, data);
    }
    if (b->out.len == headers) {
        b->out.len = 0;
    } else {
        b->first = false;
    }
    if (b->format->keeps_last && begins_with_headers(b->format, b->out)) {
        b->key.len = 0;
        bstr_xappend(b, &b->key, b->out);
    }
    return b->out;
}

bstr aml_bitstream_end(struct aml_bitstream *b)
{
    static const uint8_t stuffing[STUFFING];
    b->out.len = 0;
    if (b->key.len) {
        // Once is not enough: the chip was not done with a picture that had
        // only the stuffing behind it. The second one stays inside.
        for (int n = 0; n < 2; n++)
            bstr_xappend(b, &b->out, b->key);
        bstr_xappend(b, &b->out, (bstr){(uint8_t *)stuffing, STUFFING});
    }
    return b->out;
}

void aml_bitstream_reset(struct aml_bitstream *b)
{
    av_bsf_flush(b->filter);
    b->first = true;
    b->key.len = 0;
}

void aml_bitstream_close(struct aml_bitstream *b)
{
    if (!b)
        return;
    av_bsf_free(&b->filter);
    av_packet_free(&b->packet);
    mp_free_av_packet(&b->borrowed);
    talloc_free(b);
}
