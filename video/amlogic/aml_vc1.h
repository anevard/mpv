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

struct demux_packet;
struct mp_codec_params;

// The times of a VC-1 film's pictures. In Matroska it mostly tells only when
// each one is decoded (dts), but it has to be known when each one is shown (pts).
struct aml_vc1;

// Return NULL for a film in another format.
struct aml_vc1 *aml_vc1_create(void *ta_parent, const struct mp_codec_params *codec);

// Add the film's next packet. It belongs to aml_vc1 now.
void aml_vc1_add(struct aml_vc1 *v, struct demux_packet *packet);

// The film is over: no packet follows before a reset.
void aml_vc1_end(struct aml_vc1 *v);

// Return the next packet, in the order they were added, once its pts is known,
// else NULL. It belongs to the caller. *skipped tells that the picture is the
// last one again: the chip may not give it out.
struct demux_packet *aml_vc1_next(struct aml_vc1 *v, bool *skipped);

// Call it with the pts of each picture that comes out of the chip. Return true if
// a later one is out already, so that it must not be shown any more. The chip
// gives a picture out too late if skipped ones follow it: it does not count them.
bool aml_vc1_is_late(struct aml_vc1 *v, double pts);

// Forget all packets: after a seek, and before it is freed. NULL is allowed.
void aml_vc1_reset(struct aml_vc1 *v);
