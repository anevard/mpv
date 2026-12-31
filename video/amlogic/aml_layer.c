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

#include <libavutil/crc.h>

#include "aml_layer.h"
#include "mpv_talloc.h"

#define HEVC_DOVI 62    // Dolby Vision's metadata

#define PREFIX 25       // the first byte of the metadata
#define END 0x80        // and the last one, behind a checksum of 4 bytes
#define MAX_PIECES 8    // of the curve for one colour

struct reader {
    bstr data;
    size_t bit;
    bool bad;           // something was wrong; all that is read after it means nothing
};

// What the later parts of the metadata depend on.
struct header {
    int base_depth;     // bits of a base layer's sample
    int layer_depth;    // and of an enhancement layer's
    int fraction;       // bits of a number behind the point
    bool layer_used;
};

static const bstr start_code = {(unsigned char *)"\0\0\1", 3};

// Return the first unit 62 without its header, and without the bytes 3 that are
// in it only so that it has no start code inside. It belongs to ta_parent.
static bstr find_metadata(void *ta_parent, bstr data)
{
    int pos;
    while ((pos = bstr_find(data, start_code)) >= 0) {
        data = bstr_cut(data, pos + start_code.len);
        if (data.len < 2 || (data.start[0] >> 1 & 0x3f) != HEVC_DOVI)
            continue;
        int end = bstr_find(data, start_code);
        bstr unit = {talloc_size(ta_parent, data.len), 0};
        int zeros = 0;
        for (size_t n = 2; n < (end < 0 ? data.len : end); n++) {
            uint8_t byte = data.start[n];
            if (zeros >= 2 && byte == 3) {
                zeros = 0;
                continue;
            }
            zeros = byte ? 0 : zeros + 1;
            unit.start[unit.len++] = byte;
        }
        // Zeros behind the unit are not a part of it.
        while (unit.len && !unit.start[unit.len - 1])
            unit.len--;
        return unit;
    }
    return (bstr){0};
}

static bool is_whole(bstr unit)
{
    if (unit.len < 6 || unit.start[0] != PREFIX || unit.start[unit.len - 1] != END)
        return false;
    // With the checksum itself in it, the sum is 0.
    return !av_crc(av_crc_get_table(AV_CRC_32_IEEE), -1, unit.start + 1, unit.len - 2);
}

static void must(struct reader *r, bool ok)
{
    r->bad |= !ok;
}

// num is at most 32.
static uint32_t read_bits(struct reader *r, int num)
{
    must(r, num <= r->data.len * 8 - r->bit);
    uint32_t value = 0;
    for (int n = 0; n < num && !r->bad; n++) {
        value = value << 1 | (r->data.start[r->bit / 8] >> (7 - r->bit % 8) & 1);
        r->bit++;
    }
    return value;
}

// Read a number of variable length (Exp-Golomb code). Return 0 if it is above max.
static uint32_t read_number(struct reader *r, uint32_t max)
{
    int zeros = 0;
    while (!read_bits(r, 1) && !r->bad)
        zeros++;
    must(r, zeros < 32);
    uint32_t value = r->bad ? 0 : (UINT32_C(1) << zeros) - 1 + read_bits(r, zeros);
    must(r, value <= max);
    return r->bad ? 0 : value;
}

// Read a value with a fraction. Return whether it is `whole` and nothing more.
static bool read_value_is(struct reader *r, const struct header *h, uint32_t whole)
{
    bool same = read_number(r, UINT32_MAX) == whole;
    return !read_bits(r, h->fraction) && same;
}

static struct header read_header(struct reader *r)
{
    struct header h = {0};
    must(r, read_bits(r, 6) == 2);              // the type
    must(r, !(read_bits(r, 11) & 0x700));       // the format
    read_bits(r, 4 + 4);                        // profile and level
    must(r, read_bits(r, 1));                   // the rest of the header is there
    read_bits(r, 1);                            // chroma resampling
    must(r, !read_bits(r, 2));                  // values with a fixed point
    h.fraction = read_number(r, 32);
    read_bits(r, 2 + 1);                        // normalized, full range
    h.base_depth = read_number(r, 8) + 8;
    // Above its lower 8 bits is something else.
    int layer_depth = read_number(r, 0xffff) & 0xff;
    must(r, layer_depth <= 8);
    h.layer_depth = layer_depth + 8;
    read_number(r, 8);                          // bits of the whole picture's samples
    read_bits(r, 1 + 3 + 1);                    // resampling, compression, resampling
    h.layer_used = !read_bits(r, 1);
    read_bits(r, 1);                            // more metadata follow
    must(r, !read_bits(r, 1));                  // taken from a unit before this one
    return h;
}

// How the base layer becomes the picture. It only has to be passed over.
static void skip_curves(struct reader *r, const struct header *h, const int pieces[3])
{
    for (int c = 0; c < 3; c++) {
        for (int n = 0; n < pieces[c] && !r->bad; n++) {
            int values;
            if (read_number(r, 1)) {
                int order = read_bits(r, 2) + 1;
                must(r, order <= 3);
                values = 1 + order * 7;
            } else {
                int order = read_number(r, 1) + 1;
                // A piece of the other kind of line is described nowhere.
                must(r, order == 2 || !read_bits(r, 1));
                values = order + 1;
            }
            for (int v = 0; v < values; v++)
                read_value_is(r, h, 0);         // a sign changes nothing in its length
        }
    }
}

// Return whether the enhancement layer changes nothing in the picture.
static bool read_is_neutral(struct reader *r, const struct header *h)
{
    int pieces[3];
    read_number(r, 15);                         // the number of this set of values
    read_number(r, UINT32_MAX);                 // colour space
    read_number(r, UINT32_MAX);                 // and chroma format
    for (int c = 0; c < 3; c++) {
        pieces[c] = read_number(r, MAX_PIECES - 1) + 1;
        for (int n = 0; n < pieces[c] + 1; n++)
            read_bits(r, h->base_depth);
    }
    must(r, !read_bits(r, 3));                  // the only known way to add the layer
    read_bits(r, h->base_depth);
    read_bits(r, h->base_depth);
    must(r, !read_number(r, UINT32_MAX));       // one part from side to side
    must(r, !read_number(r, UINT32_MAX));       // and from top to bottom
    skip_curves(r, h, pieces);

    bool neutral = true;
    for (int c = 0; c < 3; c++) {
        neutral &= !read_bits(r, h->layer_depth);   // offset
        neutral &= read_value_is(r, h, 1);          // highest value
        neutral &= read_value_is(r, h, 0);          // slope
        neutral &= read_value_is(r, h, 0);          // threshold
    }
    return neutral;
}

enum aml_layer aml_layer_read(bstr data)
{
    void *tmp = talloc_new(NULL);
    enum aml_layer layer = AML_LAYER_UNKNOWN;
    bstr unit = find_metadata(tmp, data);
    if (is_whole(unit)) {
        struct reader r = {bstr_splice(unit, 1, unit.len - 5)};
        struct header h = read_header(&r);
        bool full = h.layer_used && !read_is_neutral(&r, &h);
        if (!r.bad)
            layer = full ? AML_LAYER_FULL : AML_LAYER_MINIMAL;
    }
    talloc_free(tmp);
    return layer;
}
