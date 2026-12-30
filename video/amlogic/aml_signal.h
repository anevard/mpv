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

struct aml_sysfs;
struct mp_log;

// Whether the chip sends HDR or SDR, and what leaves the HDMI port.
struct aml_signal;

// Has to come before the first picture. A film goes out as it is, and HDR is
// made SDR only for a display that does not take it, or always with force_sdr.
// s puts back what the driver had.
struct aml_signal *aml_signal_start(void *ta_parent, struct mp_log *log,
                                    struct aml_sysfs *s, bool force_sdr);

// A film begins, or it needs another mode.
void aml_signal_changed(struct aml_signal *signal);

// The chip was given a picture of the film. Some time after each change, this
// logs once what leaves the port.
void aml_signal_picture(struct aml_signal *signal);
