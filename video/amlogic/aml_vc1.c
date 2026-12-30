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

#include <math.h>
#include <string.h>

#include "aml_vc1.h"
#include "common/common.h"
#include "demux/packet.h"
#include "demux/stheader.h"
#include "misc/bstr.h"
#include "mpv_talloc.h"

// Unit types, behind a start code 00 00 01.
#define SEQUENCE 0x0f
#define PICTURE 0x0d

// No film has so many B pictures in a row: do not wait for an end of them.
#define MAX_WAITING 16

// If a time is this much earlier than the last one, the film's times begin anew.
#define MAX_LATE_S 5

enum picture_type {
    REFERENCE,      // others are decoded from it: I and P
    B_PICTURE,      // none is: B and BI
    SKIPPED,        // the last reference again, and one itself
};

struct waiting {
    struct demux_packet *packet;
    enum picture_type type;
};

struct aml_vc1 {
    double duration;            // of a picture in s, 0 if unknown
    bool interlaced;            // the film's pictures tell whether each one is
    bool ended;
    struct waiting *waiting;    // oldest first
    int num_waiting;
    double latest_out;          // the pts of the last picture that was not late
};

// The type is in the first byte of a picture's data.
static enum picture_type picture_type(unsigned int bits, bool interlaced)
{
    if (interlaced) {
        // First 0, 10 or 11: whole, two fields in one, or two fields apart.
        // The last has 3 bits for the types of both, and 4 to 7 are B and BI.
        if ((bits & 0xc0) == 0xc0)
            return bits & 0x20 ? B_PICTURE : REFERENCE;
        bits <<= bits & 0x80 ? 2 : 1;
    }
    // P is 0, B 10, I 110, BI 1110, and a skipped one 1111.
    if ((bits & 0xc0) == 0x80 || (bits & 0xf0) == 0xe0)
        return B_PICTURE;
    return (bits & 0xf0) == 0xf0 ? SKIPPED : REFERENCE;
}

// Go through the headers up to the picture's data and return that. Without a
// start code in front the packet is only that data.
static bstr read_headers(struct aml_vc1 *v, bstr packet)
{
    static const bstr start_code = {(uint8_t *)"\0\0\1", 3};
    bstr rest = packet;
    int pos;
    while ((pos = bstr_find(rest, start_code)) >= 0) {
        rest = bstr_cut(rest, pos + start_code.len);
        // The sequence header has this flag behind 41 other bits.
        if (rest.len > 6 && rest.start[0] == SEQUENCE)
            v->interlaced = rest.start[6] & 0x40;
        if (rest.len && rest.start[0] == PICTURE)
            return bstr_cut(rest, 1);
    }
    return packet;
}

struct aml_vc1 *aml_vc1_create(void *ta_parent, const struct mp_codec_params *codec)
{
    if (!codec->codec || strcmp(codec->codec, "vc1") != 0)
        return NULL;
    struct aml_vc1 *v = talloc_zero(ta_parent, struct aml_vc1);
    v->duration = codec->fps > 0 ? 1 / codec->fps : 0;
    aml_vc1_reset(v);
    read_headers(v, (bstr){codec->extradata, codec->extradata_size});
    return v;
}

void aml_vc1_add(struct aml_vc1 *v, struct demux_packet *packet)
{
    bstr data = read_headers(v, (bstr){packet->buffer, packet->len});
    struct waiting new = {
        .packet = packet,
        .type = picture_type(data.len ? data.start[0] : 0, v->interlaced),
    };
    MP_TARRAY_APPEND(v, v->waiting, v->num_waiting, new);
}

void aml_vc1_end(struct aml_vc1 *v)
{
    v->ended = true;
}

// When the oldest picture is shown. A B picture is shown when it is decoded, any
// other one when the next one that is no B picture is decoded. Return false if
// that one is still to come.
static bool find_pts(struct aml_vc1 *v, double *pts)
{
    struct waiting *oldest = &v->waiting[0];
    *pts = oldest->packet->pts;
    if (*pts != MP_NOPTS_VALUE)
        return true;
    *pts = oldest->packet->dts;
    if (oldest->type == B_PICTURE)
        return true;

    for (int n = 1; n < v->num_waiting; n++) {
        *pts = v->waiting[n].packet->dts;
        if (v->waiting[n].type != B_PICTURE)
            return true;
    }
    *pts = MP_ADD_PTS(*pts, v->duration);
    return v->ended || v->num_waiting > MAX_WAITING;
}

struct demux_packet *aml_vc1_next(struct aml_vc1 *v, bool *skipped)
{
    double pts;
    if (!v->num_waiting || !find_pts(v, &pts))
        return NULL;
    struct demux_packet *packet = v->waiting[0].packet;
    *skipped = v->waiting[0].type == SKIPPED;
    packet->pts = pts;
    MP_TARRAY_REMOVE_AT(v->waiting, v->num_waiting, 0);
    return packet;
}

bool aml_vc1_is_late(struct aml_vc1 *v, double pts)
{
    if (pts == MP_NOPTS_VALUE)
        return false;
    if (pts < v->latest_out && pts > v->latest_out - MAX_LATE_S)
        return true;
    v->latest_out = pts;
    return false;
}

void aml_vc1_reset(struct aml_vc1 *v)
{
    if (!v)
        return;
    for (int n = 0; n < v->num_waiting; n++)
        free_demux_packet(v->waiting[n].packet);
    v->num_waiting = 0;
    v->ended = false;
    v->latest_out = -INFINITY;
}
