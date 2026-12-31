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

#pragma once

#include <stdbool.h>

#include "misc/bstr.h"

struct demux_packet;
struct mp_codec_params;
struct mp_log;

// Turns mpv's packets into what the video chip takes: units that begin with a
// start code, without those the chip must not get.
struct aml_bitstream;

// What stays in the film of Dolby Vision: only for a chip that was told to use it.
enum aml_keep {
    AML_KEEP_NONE,
    AML_KEEP_METADATA,  // HEVC unit 62
    AML_KEEP_LAYER,     // and unit 63, an enhancement layer
};

// Return NULL if the format is not supported or the film's header is damaged.
struct aml_bitstream *aml_bitstream_open(struct mp_log *log,
                                         const struct mp_codec_params *codec,
                                         enum aml_keep keep);

// Return the packet as the chip takes it, valid until the next call. The packet
// itself is not changed. The result is empty if nothing in the packet is for
// the chip, or if it is damaged; the next packet can follow all the same.
// The first result after open or reset has the film's parameter sets in it.
bstr aml_bitstream_convert(struct aml_bitstream *b, struct demux_packet *packet);

// Return what the chip needs after the film's last picture to give out all of
// them, valid until the next call. It is empty for most formats, and if there
// was no picture. The chip shows nothing of it.
bstr aml_bitstream_end(struct aml_bitstream *b);

// Call it after a seek: the next packet does not follow the last one.
void aml_bitstream_reset(struct aml_bitstream *b);

// NULL is allowed.
void aml_bitstream_close(struct aml_bitstream *b);
