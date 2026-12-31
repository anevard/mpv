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

#include <stdlib.h>

#include "aml_display.h"
#include "aml_dovi.h"
#include "aml_mode.h"
#include "aml_sysfs.h"
#include "common/common.h"
#include "common/msg.h"
#include "mpv_talloc.h"
#include "osdep/timer.h"

// 1: the video layer is off. 2: it is off until the next picture.
#define DISABLE_VIDEO "/sys/class/video/disable_video"
// What Dolby Vision's part of the chip makes now, in the numbers of dv_mode.
#define TARGET_MODE "/sys/module/aml_media/parameters/amdv_target_mode"
// Bits 0 to 2, all of them: the device can do Dolby Vision.
#define SUPPORT_INFO "/sys/class/amdolby_vision/support_info"
// Which pictures the decoder gives out. 1: all from the first whole one on, 2:
// only those without an error, which is the driver's own value. With 2, one of
// the two layers could lose a picture that the other one still has.
#define NAL_SKIP_POLICY "/sys/module/amvdec_h265/parameters/nal_skip_policy"

enum { TV_LED, PLAYER_LED };                                // dv_ll_policy
enum { FOLLOW = 1, FORCE = 2 };                             // dv_policy
enum { HDR10 = 2, SDR_10BIT = 3, SDR_8BIT = 4, BYPASS = 5 };    // dv_mode

#define WAIT_MS 1000    // at most, until that part of the chip is at rest

struct aml_dovi {
    struct mp_log *log;
    struct aml_display *display;
    struct aml_sysfs *sysfs;
    bool supported;     // by the chip and what the driver has loaded for it
    bool force_sdr;
    bool always;
    struct aml_dovi_choice now;    // for the last film
    int found[AML_NUM_SWITCHES];
    bool layer_on;      // the switches of a full second layer may be on
    int commits;        // mode commits of the display that were looked at
    bool port_dolby;    // the last one chose Dolby Vision's colour format
    bool asked;         // for a commit, since the film began
};

static bool takes_any(const struct aml_display_caps *caps)
{
    return caps->dv_tv_led || caps->dv_player_led;
}

// Many displays take Dolby Vision in all modes but 2160p50 and 2160p60. The
// driver has the same rule for what it makes of the film.
static bool is_taken(const struct aml_display_caps *caps, const struct aml_mode *mode)
{
    bool is_fast_2160p = mode && mode->h >= 2160 && mode->rate >= 50;
    return takes_any(caps) && (caps->dv_2160p60 || !is_fast_2160p);
}

struct aml_dovi_choice aml_dovi_choose(int profile, enum aml_layer layer,
                                       const struct aml_mode *mode,
                                       const struct aml_display_caps *caps,
                                       bool supported, bool force_sdr, bool always)
{
    bool taken = is_taken(caps, mode);
    always = always && !takes_any(caps);
    if (!profile)
        return (struct aml_dovi_choice){.why = "the film has none"};
    if (!caps->dv_switches)
        return (struct aml_dovi_choice){.why = "the driver has no switches for it"};
    if (!supported)
        return (struct aml_dovi_choice){.why = "the driver says that this device cannot do it"};
    // Without its second layer the chip would show the film in wrong colors.
    bool two_layers = profile == 7 && layer == AML_LAYER_FULL;
    if (two_layers && !caps->dv_debug)
        return (struct aml_dovi_choice){.why = "the driver has no switch for a full second layer, "
                                               "so only the base layer is played"};
    if (profile == 7 && layer == AML_LAYER_UNKNOWN)
        return (struct aml_dovi_choice){.why = "its second layer is of an unknown kind, "
                                               "so only the base layer is played"};
    if (profile != 5 && profile != 7 && profile != 8)
        return (struct aml_dovi_choice){.why = "of this profile only the base layer is played"};
    // Profile 5 has no base layer that could be looked at.
    bool needs_chip = profile == 5 || always;
    if (!needs_chip && force_sdr)
        return (struct aml_dovi_choice){.why = "SDR is asked for, and the base layer gives it"};
    if (!needs_chip && !taken)
        return (struct aml_dovi_choice){.why = "the display takes none in this mode, "
                                               "so the base layer is played"};

    struct aml_dovi_choice c = {.on = true, .two_layers = two_layers,
                                .ll_policy = PLAYER_LED, .policy = FOLLOW};
    if (force_sdr) {
        c.policy = FORCE;
        c.mode = SDR_8BIT;
        c.why = "SDR is asked for, and the chip makes it";
    } else if (!taken) {
        c.why = "the display takes none in this mode, so the chip makes HDR10 or SDR of it";
    } else {
        c.passed_on = true;
        c.ll_policy = caps->dv_tv_led ? TV_LED : PLAYER_LED;
        c.why = caps->dv_tv_led ? "the display takes it, TV-led" :
                                  "the display takes it, player-led only";
    }
    return c;
}

static bool set(struct aml_dovi *dovi, enum aml_display_switch which, int value)
{
    return aml_display_set_switch(dovi->display, which, value);
}

static int get(struct aml_dovi *dovi, enum aml_display_switch which)
{
    return aml_display_get_switch(dovi->display, which);
}

// The port gets Dolby Vision's colour format with a mode commit while Dolby
// Vision is on, but not if the chip makes something else of it. That it does
// so is known only from the film's first picture on.
static bool makes_something_else(struct aml_dovi *dovi)
{
    char *target = aml_sysfs_get(dovi, TARGET_MODE);
    int mode = target ? atoi(target) : BYPASS;
    talloc_free(target);
    return mode == HDR10 || mode == SDR_10BIT || mode == SDR_8BIT;
}

static bool is_supported(struct aml_dovi *dovi)
{
    char *info = aml_sysfs_get(dovi, SUPPORT_INFO);
    int bits = info ? atoi(info) : 0;
    talloc_free(info);
    return (bits & 7) == 7;
}

struct aml_dovi *aml_dovi_create(void *ta_parent, struct mp_log *log,
                                 struct aml_display *display, struct aml_sysfs *s,
                                 bool force_sdr, bool always)
{
    struct aml_dovi *dovi = talloc_zero(ta_parent, struct aml_dovi);
    dovi->log = log;
    dovi->display = display;
    dovi->sysfs = s;
    dovi->supported = is_supported(dovi);
    dovi->force_sdr = force_sdr;
    dovi->always = always;
    for (int n = 0; n < AML_NUM_SWITCHES; n++)
        dovi->found[n] = get(dovi, n);
    dovi->commits = aml_display_caps(display)->mode_commits;
    dovi->port_dolby = dovi->found[AML_DV_ENABLE] == 1 && !makes_something_else(dovi);
    // A player that was killed may have left them on, and they cannot be read.
    dovi->layer_on = aml_display_caps(display)->dv_debug;
    return dovi;
}

// Any value may be there from another player, so all of them are written.
static bool switch_on(struct aml_dovi *dovi, const struct aml_dovi_choice *c)
{
    return set(dovi, AML_DV_ENABLE, 1) &&
           set(dovi, AML_DV_LL_POLICY, c->ll_policy) &&
           set(dovi, AML_DV_POLICY, c->policy) &&
           (c->policy != FORCE || set(dovi, AML_DV_MODE, c->mode)) &&
           set(dovi, AML_HDR10PLUS, 0);
}

static bool send(struct aml_dovi *dovi, const char *text)
{
    return aml_display_send_dv_debug(dovi->display, text);
}

// For a full second layer, after switch_on. The driver uses such a layer only if
// both of its switches are on. A mode commit does not change them.
static bool switch_on_layer(struct aml_dovi *dovi)
{
    dovi->layer_on = true;
    return send(dovi, "enable_fel 1") &&
           send(dovi, "enable_mel 1") &&
           aml_sysfs_set(dovi->sysfs, NAL_SKIP_POLICY, "1");
}

// All of it, also if a part fails: what is left on would harm the next film.
static void switch_off_layer(struct aml_dovi *dovi)
{
    send(dovi, "enable_fel 0");
    send(dovi, "enable_mel 0");
    send(dovi, "force_unmap");
    aml_sysfs_set(dovi->sysfs, NAL_SKIP_POLICY, "2");
    dovi->layer_on = false;
}

// The driver keeps the last picture on the screen. With Dolby Vision switched on
// or off it would have wrong colours.
static void go_black(struct aml_dovi *dovi)
{
    aml_sysfs_set(dovi->sysfs, DISABLE_VIDEO, "1");
}

static void show_next_picture(struct aml_dovi *dovi)
{
    aml_sysfs_set(dovi->sysfs, DISABLE_VIDEO, "2");
}

static void switch_off(struct aml_dovi *dovi)
{
    go_black(dovi);
    // As long as a mode is forced, the chip does not come to rest by itself.
    if (get(dovi, AML_DV_POLICY) == FORCE)
        set(dovi, AML_DV_MODE, BYPASS);

    int64_t end = mp_time_ns() + MP_TIME_MS_TO_NS(WAIT_MS);
    while (get(dovi, AML_DV_STATUS) > 0 || get(dovi, AML_DV_VIDEO_ON) == 1) {
        if (mp_time_ns() >= end) {
            MP_WARN(dovi, "Dolby Vision does not come to rest and is switched off as it is.\n");
            break;
        }
        mp_sleep_ns(MP_TIME_MS_TO_NS(10));
    }

    set(dovi, AML_HDR10PLUS, 1);
    set(dovi, AML_DV_ENABLE, 0);
    if (dovi->layer_on)
        switch_off_layer(dovi);
    show_next_picture(dovi);
}

// What the mode commits since the last look have changed.
static void look_at_commits(struct aml_dovi *dovi)
{
    int commits = aml_display_caps(dovi->display)->mode_commits;
    if (commits == dovi->commits)
        return;
    dovi->commits = commits;
    dovi->port_dolby = dovi->now.on && !makes_something_else(dovi);
    if (!dovi->now.on && get(dovi, AML_DV_ENABLE) == 1)
        MP_WARN(dovi, "The driver switched Dolby Vision on with the mode, and no film asks for it.\n");
    // The driver sets dv_policy anew each time, never to a forced mode.
    if (dovi->now.on && get(dovi, AML_DV_POLICY) != dovi->now.policy)
        switch_on(dovi, &dovi->now);
}

bool aml_dovi_begin(struct aml_dovi *dovi, int profile, enum aml_layer layer,
                    const struct aml_mode *mode)
{
    // The film before may have been left between its mode and its first picture.
    look_at_commits(dovi);
    struct aml_dovi_choice c =
        aml_dovi_choose(profile, layer, mode, aml_display_caps(dovi->display),
                        dovi->supported, dovi->force_sdr, dovi->always);
    mp_msg(dovi->log, profile ? MSGL_INFO : MSGL_V, "Dolby Vision %s (profile %d%s): %s\n",
           c.on ? "on" : "off", profile,
           profile != 7 || layer == AML_LAYER_UNKNOWN ? "" :
           layer == AML_LAYER_FULL ? ", full second layer" : ", minimal second layer", c.why);

    // Off in between: until this film's first picture, the driver would choose
    // the port's colour format by what the chip made of the film before. And the
    // second layer is switched off only after Dolby Vision itself, also before
    // the first film that has none.
    bool is_other = dovi->now.on && (c.passed_on != dovi->now.passed_on ||
                                     c.two_layers != dovi->now.two_layers);
    if (c.on && (is_other || (dovi->layer_on && !c.two_layers))) {
        switch_off(dovi);
        dovi->now.on = false;
    }
    // The display and the options stay the same, so all other films that need it
    // on need the same values.
    if (c.on && !dovi->now.on) {
        go_black(dovi);
        bool done = switch_on(dovi, &c) && (!c.two_layers || switch_on_layer(dovi));
        show_next_picture(dovi);
        if (!done) {
            MP_ERR(dovi, "The driver refuses Dolby Vision, so it stays off.\n");
            c = (struct aml_dovi_choice){0};
        }
    }
    if (!c.on && get(dovi, AML_DV_ENABLE) == 1)
        switch_off(dovi);
    dovi->now = c;
    dovi->asked = false;
    return c.on;
}

bool aml_dovi_commit_now(struct aml_dovi *dovi)
{
    look_at_commits(dovi);
    if (dovi->asked || dovi->port_dolby == dovi->now.passed_on)
        return false;
    // Too early, a commit would choose the wrong format once more.
    if (dovi->now.on && !dovi->now.passed_on && !makes_something_else(dovi))
        return false;
    dovi->asked = true;
    return true;
}

void aml_dovi_end(struct aml_dovi *dovi)
{
    // The last film, too, may have been left before its first picture.
    look_at_commits(dovi);
    if (dovi->now.on)
        switch_off(dovi);
    if (dovi->port_dolby && dovi->found[AML_DV_ENABLE] != 1)
        aml_display_commit_at_close(dovi->display);
    // dv_mode cannot be put back: it reads as what the chip does now.
    static const enum aml_display_switch order[] = {
        AML_DV_LL_POLICY, AML_DV_POLICY, AML_HDR10PLUS, AML_DV_ENABLE,
    };
    for (int n = 0; n < MP_ARRAY_SIZE(order); n++) {
        int found = dovi->found[order[n]];
        if (get(dovi, order[n]) != found)
            set(dovi, order[n], found);
    }
}
