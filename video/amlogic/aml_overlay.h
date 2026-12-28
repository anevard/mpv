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

#include "sub/osd.h"

struct aml_display;
struct mpv_global;

// mpv's subtitles and messages as the picture of the graphics plane.
struct aml_overlay;

// The size of that picture. The display scales it to the size of its mode.
#define AML_OVERLAY_W 1920
#define AML_OVERLAY_H 1080

// Return NULL if there is no memory for the pictures. Shows nothing yet.
struct aml_overlay *aml_overlay_create(void *ta_parent, struct mpv_global *global,
                                       struct aml_display *display);

// Show what mpv has on the screen now, if it differs from what is shown. The
// first call always shows a picture, an empty one if there is nothing.
//  res: AML_OVERLAY_W x AML_OVERLAY_H, with the borders around the film
// Never waits. Return false if the display is still busy with the previous
// picture: call it again at the next refresh. A picture that the driver refuses
// is not tried again, only the next one that differs.
bool aml_overlay_draw(struct aml_overlay *o, struct osd_state *osd,
                      struct mp_osd_res res, double pts);

// The last picture stays until aml_display_close. NULL is allowed.
void aml_overlay_destroy(struct aml_overlay *o);
