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

// The way of the decoded pictures through the driver, for the decoders whose
// port has no setting for it. They follow the driver's map "default".
struct aml_vfm;

// Let the pictures go through these parts of the driver, in this order, for
// example "amlvideo amvideo". Return NULL, with a line in the log, if the map
// cannot be read or written. No decoder that follows the map may be open.
struct aml_vfm *aml_vfm_set(struct mp_log *log, const char *parts);

// Put the way back that was found, once the decoder is closed. NULL is allowed.
void aml_vfm_restore(struct aml_vfm *v);
