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

#include "common/common.h"
#include "mpv_talloc.h"
#include "sub/draw_bmp.h"
#include "video/mp_image.h"
#include "aml_display.h"
#include "aml_overlay.h"

// One is on the screen, one may be on its way there, one is free to draw in.
#define NUM_PICTURES 3

struct picture {
    struct aml_display_buffer *buf;
    struct mp_rect drawn[8];    // the rest of it is transparent
    int num_drawn;
};

struct aml_overlay {
    struct aml_display *display;
    struct mp_draw_sub_cache *cache;
    struct picture pictures[NUM_PICTURES];
    int next;                   // the free one
    bool waiting;               // it is drawn, but the display was still busy
    int64_t change_id;          // what was drawn last, 0 for nothing yet
};

struct aml_overlay *aml_overlay_create(void *ta_parent, struct mpv_global *global,
                                       struct aml_display *display)
{
    struct aml_overlay *o = talloc_zero(ta_parent, struct aml_overlay);
    o->display = display;
    o->cache = mp_draw_sub_alloc(o, global);
    for (int n = 0; n < NUM_PICTURES; n++) {
        o->pictures[n].buf = aml_display_new_buffer(display, AML_OVERLAY_W, AML_OVERLAY_H);
        if (!o->pictures[n].buf) {
            talloc_free(o);
            return NULL;
        }
    }
    return o;
}

static uint8_t *pixel(struct aml_display_buffer *buf, struct mp_rect rc)
{
    return buf->data + rc.y0 * (ptrdiff_t)buf->stride + rc.x0 * 4;
}

// The buffer is slow to read, so it is only written to.
static void copy_picture(struct picture *pic, struct mp_image *img,
                         const struct mp_rect *rects, int num)
{
    struct aml_display_buffer *buf = pic->buf;
    for (int n = 0; n < pic->num_drawn; n++) {
        struct mp_rect rc = pic->drawn[n];
        memset_pic(pixel(buf, rc), 0, mp_rect_w(rc) * 4, mp_rect_h(rc), buf->stride);
    }
    for (int n = 0; n < num; n++) {
        struct mp_rect rc = rects[n];
        memcpy_pic(pixel(buf, rc), mp_image_pixel_ptr(img, 0, rc.x0, rc.y0),
                   mp_rect_w(rc) * 4, mp_rect_h(rc), buf->stride, img->stride[0]);
        pic->drawn[n] = rc;
    }
    pic->num_drawn = num;
}

bool aml_overlay_draw(struct aml_overlay *o, struct osd_state *osd,
                      struct mp_osd_res res, double pts)
{
    mp_assert(res.w == AML_OVERLAY_W && res.h == AML_OVERLAY_H);
    struct picture *pic = &o->pictures[o->next];

    struct sub_bitmap_list *sbs = osd_render(osd, res, pts, 0, mp_draw_sub_formats);
    if (sbs->change_id != o->change_id) {
        struct mp_rect rects[MP_ARRAY_SIZE(pic->drawn)], changed;
        int num_rects, num_changed;
        struct mp_image *img =
            mp_draw_sub_overlay(o->cache, sbs, rects, MP_ARRAY_SIZE(rects), &num_rects,
                                &changed, 1, &num_changed);
        if (img) {
            copy_picture(pic, img, rects, num_rects);
            o->change_id = sbs->change_id;
            o->waiting = true;
        }
    }
    talloc_free(sbs);

    if (o->waiting) {
        enum aml_show_result result = aml_display_show_plane(o->display, pic->buf);
        o->waiting = result == AML_SHOW_LATER;
        // A refused picture never reached the screen, so it is still the free one.
        if (result == AML_SHOWN)
            o->next = (o->next + 1) % NUM_PICTURES;
    }
    return !o->waiting;
}

void aml_overlay_destroy(struct aml_overlay *o)
{
    talloc_free(o);
}
