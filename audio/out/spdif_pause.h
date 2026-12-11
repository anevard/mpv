/*
 * spdif_pause: IEC 61937 pause data-bursts, which fill the gaps in a
 * bitstream so a receiver sees the stream paused rather than stopped.
 *
 * A pause burst is the burst preamble (Pa, Pb, Pc = data type 3, Pd = 32
 * bits) and a 32-bit payload, its first word the gap length: 3 IEC 60958
 * frames of 4 bytes. Pure C, no Windows or mpv code (format.h for the
 * format names only), so a test program can drive it.
 *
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

#ifndef MP_SPDIF_PAUSE_H_
#define MP_SPDIF_PAUSE_H_

#include <stddef.h>

#define SPDIF_PAUSE_BYTES 12 // one pause burst

// The repetition period of pause bursts in a bitstream format's gaps
// (AF_FORMAT_S_*), in IEC 60958 frames.
int spdif_pause_period(int format);

// A gap's bytes, starting on an IEC 60958 frame: a pause burst at its start
// and every period after where a whole one fits, zeros elsewhere, so a
// burst is never cut by the data that follows the gap.
void spdif_pause_fill(void *dst, size_t bytes, int format);

#endif
