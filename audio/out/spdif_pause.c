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

#include <stdint.h>
#include <string.h>

#include "audio/format.h"
#include "spdif_pause.h"

// IEC 61937-3 gives 3 frames for AC-3 and 4 for E-AC-3, IEC 61937-5 3 for
// DTS; 3 is used for DTS-HD and TrueHD too.
int spdif_pause_period(int format)
{
    return format == AF_FORMAT_S_EAC3 ? 4 : 3;
}

void spdif_pause_fill(void *dst, size_t bytes, int format)
{
    const int period = spdif_pause_period(format);
    // Pa, Pb, Pc (pause), Pd (payload bits), the gap this burst fills, 0
    const uint16_t burst[6] = {0xF872, 0x4E1F, 3, 32, period, 0};
    memset(dst, 0, bytes);
    for (size_t at = 0; at + SPDIF_PAUSE_BYTES <= bytes; at += period * 4)
        memcpy((char *)dst + at, burst, SPDIF_PAUSE_BYTES);
}
