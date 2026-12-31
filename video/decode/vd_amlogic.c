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

#include <stdbool.h>
#include <string.h>

#include "common/codecs.h"
#include "common/common.h"
#include "common/msg.h"
#include "demux/packet.h"
#include "demux/packet_pool.h"
#include "demux/stheader.h"
#include "filters/f_decoder_wrapper.h"
#include "filters/filter_internal.h"
#include "mpv_talloc.h"
#include "video/amlogic/aml.h"
#include "video/amlogic/aml_bitstream.h"
#include "video/amlogic/aml_feed.h"
#include "video/amlogic/aml_fill.h"
#include "video/amlogic/aml_frames.h"
#include "video/amlogic/aml_layer.h"
#include "video/amlogic/aml_times.h"
#include "video/amlogic/aml_vc1.h"
#include "video/mp_image.h"

// The chip hangs if it has enough to do and gives no picture so many times in a
// row. mpv asks about every 10 ms, and not at all in a pause.
#define MAX_EMPTY_TAKES 500

// The same after the film's end: then the chip has only kept some back.
#define MAX_EMPTY_TAKES_AT_END 100

#define MAX_SIDE 8192

struct priv {
    const struct mp_codec_params *codec;
    struct aml_frames *frames;          // the output's
    enum aml_feed_path path;
    bool two_layers;                    // the film needs the port for two decoders
    struct aml_vc1 *vc1;                // NULL if the film is in another format
    struct aml_bitstream *bitstream;
    struct aml_feed *feed;              // NULL from a seek to the next picture
    struct aml_fill *fill;              // how full to keep it, NULL with one decoder
    struct aml_times times;             // of the pictures in the chip
    bstr picture;                       // waits for room in the chip, empty if none
    double picture_pts;
    bool extra;                         // the chip may not give that picture out
    bool used;                          // something was written since the port was opened
    bool all_read;                      // the film's end has come in,
    bool end_read;                      // and what has to follow its last picture,
    bool ended;                         // the chip knows it,
    bool done;                          // and it has gone out: nothing more before a reset
    bool any_out;                       // a picture has come out since the port was opened
    int empty_takes;                    // in a row, while the chip had enough to do
    bool size_warned;
    struct mp_decoder public;
};

// Called from another thread.
static void wake(void *ctx)
{
    mp_filter_wakeup(ctx);
}

static bool open_port(struct mp_filter *f)
{
    struct priv *p = f->priv;
    p->feed = aml_feed_open(f->log, &(struct aml_feed_params){
        .codec = p->codec->codec,
        .w = p->codec->disp_w,
        .h = p->codec->disp_h,
        .fps = p->codec->fps,
        .path = p->path,
        .two_layers = p->two_layers,
    });
    if (p->feed && p->two_layers)
        p->fill = aml_fill_create(f->log);
    return p->feed;
}

static void close_port(struct priv *p)
{
    aml_feed_close(p->feed);
    p->feed = NULL;
    aml_fill_close(p->fill);
    p->fill = NULL;
}

// Tell mpv that the film is over. Also if the chip fails: the video path has no
// other way to end a film. The reason is in the log by then.
static void finish(struct mp_filter *f)
{
    struct priv *p = f->priv;
    p->done = true;
    mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
}

// With p->fill: whether the next picture may be written, and whether one may be
// taken. If the port has failed, neither, and the film is over.
static struct aml_fill_answer ask_fill(struct mp_filter *f)
{
    struct priv *p = f->priv;
    struct aml_feed_level level;
    if (!aml_feed_get_level(p->feed, &level)) {
        finish(f);
        return (struct aml_fill_answer){0};
    }
    return aml_fill_ask(p->fill, &level, p->picture.len, aml_times_count(&p->times));
}

// Return the film's next packet, or NULL if it is still to come, or if the film
// is over: then p->all_read.
static struct demux_packet *read_packet(struct mp_filter *f)
{
    struct priv *p = f->priv;
    p->extra = false;
    while (1) {
        struct demux_packet *packet = p->vc1 ? aml_vc1_next(p->vc1, &p->extra) : NULL;
        if (packet || p->all_read)
            return packet;

        struct mp_frame frame = mp_pin_out_read(f->ppins[0]);
        if (frame.type == MP_FRAME_PACKET) {
            if (!p->vc1)
                return frame.data;
            aml_vc1_add(p->vc1, frame.data);
        } else if (frame.type == MP_FRAME_EOF) {
            p->all_read = true;
            if (p->vc1)
                aml_vc1_end(p->vc1);
        } else {
            if (frame.type) {
                MP_ERR(f, "unexpected frame type\n");
                mp_frame_unref(&frame);
                mp_filter_internal_mark_failed(f);
            }
            return NULL;
        }
    }
}

// Read packets until there is a picture to write. Return false if there is none:
// the next packet is still to come, or the film has ended.
static bool read_picture(struct mp_filter *f)
{
    struct priv *p = f->priv;
    while (!p->picture.len) {
        struct demux_packet *packet = read_packet(f);
        if (packet) {
            p->picture = aml_bitstream_convert(p->bitstream, packet);
            p->picture_pts = packet->pts;
            demux_packet_pool_push(f->packet_pool, packet);
        } else if (!p->all_read) {
            return false;
        } else if (!p->end_read) {
            p->picture = aml_bitstream_end(p->bitstream);
            p->end_read = p->extra = true;
        } else {
            p->ended = true;
            if (p->fill)
                aml_fill_end(p->fill);
            if (p->feed && !aml_feed_end(p->feed))
                finish(f);
            return false;
        }
    }
    return true;
}

// Write pictures until the chip has enough to do. Return false if it has not:
// then it is no wonder if none comes out.
static bool write_pictures(struct mp_filter *f)
{
    struct priv *p = f->priv;
    while (!p->ended && read_picture(f)) {
        if (!p->feed && !open_port(f)) {
            finish(f);
            return false;
        }
        bool room = p->fill ? ask_fill(f).write :
                    !aml_times_full(&p->times) && aml_feed_room(p->feed, p->picture.len);
        if (!room)
            return true;

        p->used = true;
        switch (aml_feed_write(p->feed, aml_times_us(p->picture_pts), p->picture)) {
        case AML_WRITTEN:
            if (!p->extra)
                aml_times_add(&p->times, p->picture_pts);
            p->picture = (bstr){0};
            break;
        case AML_WRITE_LATER:
            return true;
        case AML_WRITE_FAILED:
            finish(f);
            return false;
        }
    }
    return p->ended;
}

static void drop(void *frame)
{
    aml_frames_drop(frame);
}

// Give the picture to mpv, which drops it once nothing uses it any more.
static void put_out(struct mp_filter *f, struct aml_frame *frame)
{
    struct priv *p = f->priv;
    double pts = aml_times_take(&p->times, frame->pts);
    if (p->vc1 && aml_vc1_is_late(p->vc1, pts)) {
        aml_frames_drop(frame);
        mp_filter_internal_mark_progress(f);
        return;
    }
    int w = frame->w, h = frame->h;
    if (w < 1 || h < 1 || w > MAX_SIDE || h > MAX_SIDE) {
        if (!p->size_warned)
            MP_WARN(f, "A decoded picture of %dx%d: the film's own size is used.\n", w, h);
        p->size_warned = true;
        w = p->codec->disp_w;
        h = p->codec->disp_h;
    }

    struct mp_image *img = mp_image_new_custom_ref(NULL, frame, drop);
    if (!img) {
        aml_frames_drop(frame);
        MP_ERR(f, "No memory for a decoded picture.\n");
        finish(f);
        return;
    }
    mp_image_setfmt(img, IMGFMT_AMLOGIC);
    mp_image_set_size(img, w, h);
    img->params.crop = (struct mp_rect){0, 0, w, h};
    img->planes[3] = (void *)frame;     // for the output
    img->pts = pts;
    img->dts = MP_NOPTS_VALUE;
    img->pkt_duration = p->codec->fps > 0 ? 1 / p->codec->fps : 0;
    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO, img));
}

static void take_picture(struct mp_filter *f, bool busy)
{
    struct priv *p = f->priv;
    if (!p->feed) {
        if (p->ended)
            finish(f);
        return;
    }

    bool may_take = !p->fill || ask_fill(f).take;
    if (p->done)
        return;

    struct aml_frame *frame;
    enum aml_take_result result = AML_TAKE_LATER;
    if (may_take) {
        result = aml_frames_take(p->frames, &frame);
    } else {
        aml_frames_wake_later(p->frames);
    }
    switch (result) {
    case AML_TAKEN:
        p->any_out = true;
        p->empty_takes = 0;
        put_out(f, frame);
        return;
    case AML_TAKE_FAILED:
        finish(f);
        return;
    case AML_TAKE_LATER:
        break;
    }

    // The next call comes with a packet, or when aml_frames wakes the filter.
    int left = aml_times_count(&p->times);
    p->empty_takes = busy ? p->empty_takes + 1 : 0;
    if (p->ended && !left) {
        finish(f);
    } else if (p->ended && p->any_out && p->empty_takes > MAX_EMPTY_TAKES_AT_END) {
        MP_WARN(f, "At the film's end %d pictures did not come out of the video chip.\n", left);
        finish(f);
    } else if (p->empty_takes > MAX_EMPTY_TAKES) {
        MP_ERR(f, "The video chip gives no more pictures.\n");
        finish(f);
    }
}

static void process(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->done || !mp_pin_in_needs_data(f->ppins[1]))
        return;
    bool busy = write_pictures(f);
    if (!p->done)
        take_picture(f, busy);
}

static void reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    // A port without anything in it stays open, because opening takes time.
    if (p->used || p->done) {
        // No picture may be out when the port closes.
        aml_frames_new_run(p->frames, wake, f);
        close_port(p);
    }
    aml_vc1_reset(p->vc1);
    aml_bitstream_reset(p->bitstream);
    aml_times_reset(&p->times);
    p->picture = (bstr){0};
    p->used = p->all_read = p->end_read = p->ended = p->done = p->any_out = false;
    p->empty_takes = 0;
}

static void destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    aml_frames_new_run(p->frames, NULL, NULL);
    close_port(p);
    aml_vc1_reset(p->vc1);
    aml_bitstream_close(p->bitstream);
}

static const struct mp_filter_info vd_amlogic_filter = {
    .name = "vd_amlogic",
    .priv_size = sizeof(struct priv),
    .process = process,
    .reset = reset,
    .destroy = destroy,
};

// 0 if the film has no Dolby Vision. With an enhancement layer in the same track
// it is profile 7. The chip takes Dolby Vision only with HEVC, whatever the label
// of another film says.
static int dovi_profile(const struct mp_codec_params *codec)
{
    if (!codec->dovi || !codec->codec || strcmp(codec->codec, "hevc") != 0)
        return 0;
    return codec->dv_el_present ? 7 : codec->dv_profile;
}

// Read it from the film's first packet. Only demux_mkv has that before the film
// plays; from other files the kind of the layer is unknown.
static enum aml_layer dovi_layer(struct mp_log *log, const struct mp_codec_params *codec)
{
    if (dovi_profile(codec) != 7 || !codec->first_packet)
        return AML_LAYER_UNKNOWN;
    struct aml_bitstream *b = aml_bitstream_open(log, codec, AML_KEEP_METADATA);
    if (!b)
        return AML_LAYER_UNKNOWN;
    enum aml_layer layer = aml_layer_read(aml_bitstream_convert(b, codec->first_packet));
    aml_bitstream_close(b);
    return layer;
}

// Have the output get the chip ready for the film, and open its port. Not only
// with the first packet: here mpv can still be told that the chip does not take
// the film.
static bool begin_film(struct mp_filter *f, struct aml *aml, const struct aml_film *film)
{
    struct priv *p = f->priv;
    enum aml_keep keep = AML_KEEP_NONE;
    if (aml->begin_film && aml->begin_film(aml, film))
        keep = film->dovi_profile == 7 ? AML_KEEP_LAYER : AML_KEEP_METADATA;
    p->two_layers = keep == AML_KEEP_LAYER && film->dovi_layer == AML_LAYER_FULL;
    p->bitstream = aml_bitstream_open(f->log, p->codec, keep);
    return p->bitstream && open_port(f);
}

static struct mp_decoder *create(struct mp_filter *parent,
                                 struct mp_codec_params *codec,
                                 const char *decoder)
{
    struct aml *aml = (struct aml *)
        mp_filter_load_hwdec_device(parent, IMGFMT_AMLOGIC, AV_HWDEVICE_TYPE_NONE);
    if (!aml || !aml->frames) {
        mp_err(parent->log, "The video chip's decoder is not there or in use.\n");
        return NULL;
    }

    struct mp_filter *f = mp_filter_create(parent, &vd_amlogic_filter);
    if (!f)
        return NULL;
    mp_filter_add_pin(f, MP_PIN_IN, "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");
    f->log = mp_log_new(f, parent->log, NULL);

    struct priv *p = f->priv;
    p->codec = codec;
    p->frames = aml->frames;
    p->path = aml->path;
    p->public.f = f;

    aml_frames_new_run(p->frames, wake, f);
    p->vc1 = aml_vc1_create(f, codec);
    struct aml_film film = {
        .dovi_profile = dovi_profile(codec),
        .dovi_layer = dovi_layer(f->log, codec),
        .w = codec->disp_w,
        .h = codec->disp_h,
        .fps = codec->fps,
    };
    bool ready = begin_film(f, aml, &film);
    if (!ready && p->two_layers) {
        MP_WARN(f, "Without a second decoder only the film's base layer is played.\n");
        aml_bitstream_close(p->bitstream);
        film.dovi_profile = 0;
        ready = begin_film(f, aml, &film);
    }
    if (!ready) {
        talloc_free(f);
        if (aml->begin_film)
            aml->begin_film(aml, &(struct aml_film){.none = true});
        return NULL;
    }
    return &p->public;
}

static void add_decoders(struct mp_decoder_list *list)
{
    mp_add_decoder(list, "amlogic", "amlogic", "Amlogic video chip");
}

const struct mp_decoder_fns vd_amlogic = {
    .create = create,
    .add_decoders = add_decoders,
};
