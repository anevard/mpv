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

struct mp_log;

// Ask the device on the HDMI port, the TV or the receiver, whether it takes a
// film's sound as it is. It says this anew each time, because another device
// may be there now. `codec` is FFmpeg's name; the channels and the rate are the
// film's own. Return the name that --audio-spdif has for it. That is "dts" for a
// DTS-HD film if only the DTS in it is taken. Return "" if the sound has to be
// decoded: it is not listed, the film does not say what it has, or the list
// cannot be read.
const char *aml_aud_cap_ask(struct mp_log *log, const char *codec, int channels,
                            int rate);
