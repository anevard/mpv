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

#include "common/msg.h"
#include "mpv_talloc.h"
#include "options/m_option.h"
#include "osdep/timer.h"
#include "video/amlogic/aml.h"
#include "video/amlogic/aml_display.h"
#include "video/amlogic/aml_frames.h"
#include "video/amlogic/aml_mode.h"
#include "video/amlogic/aml_overlay.h"
#include "video/amlogic/aml_signal.h"
#include "video/amlogic/aml_sysfs.h"
#include "video/mp_image.h"
#include "vo.h"

// 1: the picture goes black when a decoder closes, as at each seek. 0: the
// driver keeps the last one until the next decoder has a picture.
#define BLACKOUT_POLICY "/sys/class/video/blackout_policy"
#define DISABLE_VIDEO "/sys/class/video/disable_video"
// The part of the display that shows the film: left, top, right, bottom.
#define AXIS "/sys/class/video/axis"
// 1: a film fills that part, whatever its shape.
#define SCREEN_MODE "/sys/class/video/screen_mode"

struct priv {
    struct aml_display *display;
    struct aml_sysfs *sysfs;
    struct aml_signal *signal;
    struct aml_overlay *overlay;    // NULL if there was no memory for it
    struct aml aml;             // for the decoder
    struct mp_osd_res osd_res;
    struct mp_rect film_rect;   // where the film goes, on the overlay
    struct aml_frame *picture;  // of the frame drawn last, NULL if it has none
    bool redraw;                // that frame is only drawn once more
    int64_t refresh_time;       // when the chip took the picture, 0 if unknown
    double film_fps;            // the rate the display mode was chosen for
    bool mode_chosen;
    double initial_fps;         // option: the rate to assume before the first film, 0 for none
    bool deinterlace;           // option: films go through the driver's deinterlacer
    bool force_sdr;             // option: SDR also for a display that takes HDR
    bool max_1080p;             // option: 4K films in 1080p also on a 4K display
};

// Without a mode for the film, it plays in the mode the display is in.
static void choose_mode(struct vo *vo, const struct mp_image *film)
{
    struct priv *p = vo->priv;
    const struct aml_display_caps *caps = aml_display_caps(p->display);
    struct aml_mode_choice choice;

    p->film_fps = film->nominal_fps;
    p->mode_chosen = true;
    aml_signal_changed(p->signal);
    if (!aml_mode_choose(caps->modes, caps->num_modes, film->params.w, film->params.h,
                         film->nominal_fps, p->max_1080p, &choice))
    {
        MP_ERR(vo, "The display has no mode that can be used.\n");
        return;
    }
    if (aml_display_set_mode(p->display, choice.index, choice.fractional))
        vo_event(vo, VO_EVENT_WIN_STATE);
}

static int scale(int pos, int from, int to)
{
    return (pos * to + from / 2) / from;
}

// The overlay covers the whole display in every mode, but the driver counts in
// the mode's own pixels. So this has to come after each change of the mode.
static void place_film(struct vo *vo)
{
    struct priv *p = vo->priv;
    const struct aml_display_caps *caps = aml_display_caps(p->display);
    if (caps->current < 0)
        return;
    const struct aml_mode *mode = &caps->modes[caps->current];
    char *axis = talloc_asprintf(NULL, "%d %d %d %d",
        scale(p->film_rect.x0, AML_OVERLAY_W, mode->w),
        scale(p->film_rect.y0, AML_OVERLAY_H, mode->h),
        scale(p->film_rect.x1, AML_OVERLAY_W, mode->w) - 1,
        scale(p->film_rect.y1, AML_OVERLAY_H, mode->h) - 1);
    aml_sysfs_set(p->sysfs, SCREEN_MODE, "1");
    aml_sysfs_set(p->sysfs, AXIS, axis);
    talloc_free(axis);
}

// The decoder finds p->aml in mpv's list of devices. If the device cannot be
// opened there are no films, but the display can still be used.
static void offer_decoder(struct vo *vo)
{
    struct priv *p = vo->priv;
    p->aml = (struct aml){
        .hwdec = {.driver_name = "amlogic", .hw_imgfmt = IMGFMT_AMLOGIC},
        .frames = aml_frames_open(vo->log),
        .path = p->deinterlace ? AML_FEED_DEINTERLACE : AML_FEED_NO_DEINTERLACE,
    };
    vo->hwdec_devs = hwdec_devices_create();
    hwdec_devices_add(vo->hwdec_devs, &p->aml.hwdec);
}

// The decoder is gone by now.
static void withdraw_decoder(struct vo *vo)
{
    struct priv *p = vo->priv;
    aml_frames_close(p->aml.frames);
    p->aml.frames = NULL;
    hwdec_devices_remove(vo->hwdec_devs, &p->aml.hwdec);
    hwdec_devices_destroy(vo->hwdec_devs);
    vo->hwdec_devs = NULL;
}

static void uninit(struct vo *vo)
{
    struct priv *p = vo->priv;
    int64_t time;
    // Nothing else takes the film's last picture off the screen. It may appear
    // only at the next refresh, and could not be switched off for good before.
    aml_display_wait_refresh(p->display, &time);
    aml_sysfs_set(p->sysfs, DISABLE_VIDEO, "1");
    withdraw_decoder(vo);
    aml_overlay_destroy(p->overlay);
    aml_display_close(p->display);
    aml_sysfs_restore_all(p->sysfs);
    p->overlay = NULL;
    p->display = NULL;
}

static int preinit(struct vo *vo)
{
    struct priv *p = vo->priv;
    p->display = aml_display_open(vo, vo->log);
    if (!p->display)
        return -1;
    p->sysfs = aml_sysfs_create(vo, vo->log);
    aml_sysfs_set(p->sysfs, BLACKOUT_POLICY, "0");
    p->signal = aml_signal_start(vo, vo->log, p->sysfs, p->force_sdr);
    p->overlay = aml_overlay_create(vo, vo->global, p->display);
    if (!p->overlay)
        MP_ERR(vo, "Films play without subtitles and messages.\n");
    offer_decoder(vo);
    return 0;
}

static int query_format(struct vo *vo, int format)
{
    return format == IMGFMT_AMLOGIC;
}

static int reconfig2(struct vo *vo, struct mp_image *img)
{
    struct priv *p = vo->priv;
    // The size of mpv's made-up picture says nothing about a film.
    if (!img->params.force_window) {
        choose_mode(vo, img);
    } else if (p->initial_fps && !p->mode_chosen) {
        choose_mode(vo, &(struct mp_image){.nominal_fps = p->initial_fps});
    }

    struct mp_rect src;
    vo->dwidth = AML_OVERLAY_W;
    vo->dheight = AML_OVERLAY_H;
    vo_get_src_dst_rects(vo, &src, &p->film_rect, &p->osd_res);
    if (!img->params.force_window)
        place_film(vo);
    return 0;
}

static void draw_overlay(struct vo *vo, double pts)
{
    struct priv *p = vo->priv;
    // A display that is off takes no picture.
    if (!p->overlay || !aml_display_caps(p->display)->on)
        return;
    // In a pause no other picture would bring the next try.
    if (!aml_overlay_draw(p->overlay, vo->osd, p->osd_res, pts))
        vo->want_redraw = true;
}

static bool draw_frame(struct vo *vo, struct vo_frame *frame)
{
    struct priv *p = vo->priv;
    // There is no reconfig2 if the next film differs only in its rate.
    if (frame->current && frame->current->nominal_fps != p->film_fps) {
        choose_mode(vo, frame->current);
        place_film(vo);
    }
    draw_overlay(vo, frame->current ? frame->current->pts : 0);
    p->picture = frame->current ? (void *)frame->current->planes[3] : NULL;
    p->redraw = frame->redraw;
    return true;
}

// The chip takes one picture at a refresh. This returns after the refresh that
// takes the new one, so that the next cannot be released before it.
static void flip_page(struct vo *vo)
{
    struct priv *p = vo->priv;
    int64_t time;
    p->refresh_time = 0;
    // Nothing new to show, and a wait could make the next picture late.
    if (p->redraw)
        return;
    // A picture shown before, or one from before a seek, is refused.
    if (p->picture) {
        aml_frames_show(p->picture);
        aml_signal_picture(p->signal);
    }
    if (aml_display_wait_refresh(p->display, &time))
        p->refresh_time = mp_time_ns_from_clock(CLOCK_MONOTONIC, time);
}

// The picture is on the screen one refresh after the chip took it. That is so
// for every picture: with the later time, mpv would take them all for late.
static void get_vsync(struct vo *vo, struct vo_vsync_info *info)
{
    struct priv *p = vo->priv;
    info->displayed_time = p->refresh_time;
    info->refresh_kind = VO_REFRESH_FIXED;
}

static int control(struct vo *vo, uint32_t request, void *data)
{
    struct priv *p = vo->priv;
    switch (request) {
    case VOCTRL_GET_DISPLAY_FPS: {
        const struct aml_display_caps *caps = aml_display_caps(p->display);
        if (caps->current < 0)
            break;
        *(double *)data = aml_mode_hz(&caps->modes[caps->current], caps->fractional);
        return VO_TRUE;
    }
    }
    return VO_NOTIMPL;
}

#define OPT_BASE_STRUCT struct priv
const struct vo_driver video_out_amlogic = {
    .description = "Amlogic video chip",
    .name = "amlogic",
    .preinit = preinit,
    .query_format = query_format,
    .reconfig2 = reconfig2,
    .control = control,
    .draw_frame = draw_frame,
    .flip_page = flip_page,
    .get_vsync = get_vsync,
    .uninit = uninit,
    .priv_size = sizeof(struct priv),
    .priv_defaults = &(const struct priv) {
        .deinterlace = true,
    },
    .options = (const struct m_option[]) {
        {"deinterlace", OPT_BOOL(deinterlace)},
        {"force-sdr", OPT_BOOL(force_sdr)},
        {"initial-fps", OPT_DOUBLE(initial_fps)},
        {"max-1080p", OPT_BOOL(max_1080p)},
        {0},
    },
    .options_prefix = "amlogic",
};
