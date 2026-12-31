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
#include <stdint.h>

struct mp_log;
struct aml_mode;

// The display output and its graphics plane, through DRM. Only the DRM driver
// of the Amlogic kernel is accepted.
struct aml_display;

struct aml_display_caps {
    const struct aml_mode *modes;
    int num_modes;
    bool on;
    int current;        // index of the mode in use, -1 if off or not in the list
    bool fractional;    // it runs at 1000/1001 of its rate
    int mode_commits;   // so often the mode was set since the display was opened
    bool hdr10, hlg;
    // Dolby Vision, in the two ways this driver sends it: the display does the
    // work (TV-led) or the chip does (player-led). And if either may be 2160p60.
    bool dv_tv_led, dv_player_led, dv_2160p60;
    bool dv_switches;   // the driver has every one of enum aml_display_switch
    bool dv_debug;      // and the one for aml_display_send_dv_debug
};

// Settings of the chip's Dolby Vision that the driver has as properties of the
// display's output. They count at once, without a mode change.
enum aml_display_switch {
    AML_DV_ENABLE,      // 1: films go through Dolby Vision's part of the chip
    AML_DV_LL_POLICY,   // 0: TV-led, 1: player-led
    AML_DV_POLICY,      // 1: the driver chooses what to send, 2: it sends dv_mode
    AML_DV_MODE,        // noted only while dv_policy is 2
    AML_HDR10PLUS,      // 1: the driver may send HDR10+
    AML_DV_STATUS,      // read only: 0 once that part of the chip is at rest
    AML_DV_VIDEO_ON,    // read only: 1 while a picture goes through it
    AML_NUM_SWITCHES
};

// A picture for the graphics plane: premultiplied BGRA, black and transparent
// at first.
struct aml_display_buffer {
    uint8_t *data;
    int stride;
    int w, h;
    uint32_t handle, fb_id;     // for aml_display only
};

// Take the display over. Return NULL if there is none, or if another program
// has it. Changes nothing yet.
struct aml_display *aml_display_open(void *ta_parent, struct mp_log *log);

const struct aml_display_caps *aml_display_caps(struct aml_display *d);

// Set a mode of caps->modes. Does nothing if the display is in it already.
bool aml_display_set_mode(struct aml_display *d, int index, bool fractional);

// Set the mode in use once more, so that the driver chooses the colour format
// and depth again.
bool aml_display_commit_again(struct aml_display *d);

// Have that done by aml_display_close with the mode it puts back, also if that
// is the one in use: the display loses its picture once, not twice.
void aml_display_commit_at_close(struct aml_display *d);

// Set one of them, and wait until it is done, so that they can follow each
// other in the order that they need. Return false without a word if the driver
// lacks it. aml_display_close does not put them back: aml_dovi does.
bool aml_display_set_switch(struct aml_display *d, enum aml_display_switch which, int value);

// Its value in the driver now, -1 if there is none.
int aml_display_get_switch(struct aml_display *d, enum aml_display_switch which);

// Send one of the driver's own commands for Dolby Vision, such as "enable_fel 1".
// It is done when this returns. What the driver has cannot be read, so the caller
// has to undo it. Return false without a word if the driver takes none.
bool aml_display_send_dv_debug(struct aml_display *d, const char *text);

// Wait for the next refresh and give its time (CLOCK_MONOTONIC, ns). Return
// false if the display is off, or if no refresh came within 3 s. After such a
// failure it returns false at once for 10 s.
bool aml_display_wait_refresh(struct aml_display *d, int64_t *time);

// The buffer lives until aml_display_close. Return NULL on failure.
struct aml_display_buffer *aml_display_new_buffer(struct aml_display *d, int w, int h);

enum aml_show_result {
    AML_SHOWN,
    AML_SHOW_LATER,     // busy with the previous one: try again at the next refresh
    AML_SHOW_REFUSED,   // the driver does not take it: do not try this one again
};

// Show the buffer on the whole screen, over the video, from the next refresh
// on. Unless the result is AML_SHOWN, the previous one stays on the screen.
enum aml_show_result aml_display_show_plane(struct aml_display *d,
                                            struct aml_display_buffer *buf);

// Put the mode and the plane back as they were found, and free everything.
// NULL is allowed.
void aml_display_close(struct aml_display *d);
