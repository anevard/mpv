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

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include "aml_display.h"
#include "aml_mode.h"
#include "common/common.h"
#include "common/msg.h"
#include "mpv_talloc.h"
#include "osdep/timer.h"

#define DRIVER_NAME "meson"
#define MAX_CARDS 16
#define NO_WAIT_S 10    // after a wait for a refresh has failed

// Bits of the connector's hdr_cap property.
#define HDR_CAP_PQ  (1 << 3)
#define HDR_CAP_HLG (1 << 4)

// Bits of its dv_cap property. Player-led is what the driver sends in 4:2:2.
#define DV_CAP_2160P60    (1 << 2)
#define DV_CAP_TV_LED     (1 << 3)
#define DV_CAP_PLAYER_LED (1 << 5)

enum object { CONNECTOR, CRTC, PLANE, NUM_OBJECTS };

enum property {
    CONNECTOR_CRTC, CONNECTOR_FRACTIONAL, CONNECTOR_UPDATE,
    CONNECTOR_HDR_CAP, CONNECTOR_DV_CAP,
    CRTC_MODE, CRTC_ACTIVE, CRTC_HDR_POLICY, CRTC_DV_DEBUG,
    CRTC_SWITCHES,     // those of enum aml_display_switch, in its order
    // The plane's properties that are put back start here.
    PLANE_FB = CRTC_SWITCHES + AML_NUM_SWITCHES,
    PLANE_CRTC, PLANE_SRC_X, PLANE_SRC_Y, PLANE_SRC_W, PLANE_SRC_H,
    PLANE_X, PLANE_Y, PLANE_W, PLANE_H, PLANE_BLEND,
    NUM_PROPERTIES
};

static const struct {
    enum object object;
    const char *name;
    bool optional;      // films play without it
} property_names[] = {
    [CONNECTOR_CRTC]        = {CONNECTOR, "CRTC_ID"},
    [CONNECTOR_FRACTIONAL]  = {CONNECTOR, "FRAC_RATE_POLICY"},
    [CONNECTOR_UPDATE]      = {CONNECTOR, "UPDATE"},
    [CONNECTOR_HDR_CAP]     = {CONNECTOR, "hdr_cap"},
    [CONNECTOR_DV_CAP]      = {CONNECTOR, "dv_cap"},
    [CRTC_MODE]             = {CRTC, "MODE_ID"},
    [CRTC_ACTIVE]           = {CRTC, "ACTIVE"},
    [CRTC_HDR_POLICY]       = {CRTC, "meson.crtc.hdr_policy", true},
    [CRTC_DV_DEBUG]         = {CRTC, "dv_debug", true},
    [CRTC_SWITCHES + AML_DV_ENABLE]     = {CRTC, "dv_enable", true},
    [CRTC_SWITCHES + AML_DV_LL_POLICY]  = {CRTC, "dv_ll_policy", true},
    [CRTC_SWITCHES + AML_DV_POLICY]     = {CRTC, "dv_policy", true},
    [CRTC_SWITCHES + AML_DV_MODE]       = {CRTC, "dv_mode", true},
    [CRTC_SWITCHES + AML_HDR10PLUS]     = {CRTC, "enable_hdr10plus", true},
    [CRTC_SWITCHES + AML_DV_STATUS]     = {CRTC, "dv_status", true},
    [CRTC_SWITCHES + AML_DV_VIDEO_ON]   = {CRTC, "dv_video_on", true},
    [PLANE_FB]              = {PLANE, "FB_ID"},
    [PLANE_CRTC]            = {PLANE, "CRTC_ID"},
    [PLANE_SRC_X]           = {PLANE, "SRC_X"},
    [PLANE_SRC_Y]           = {PLANE, "SRC_Y"},
    [PLANE_SRC_W]           = {PLANE, "SRC_W"},
    [PLANE_SRC_H]           = {PLANE, "SRC_H"},
    [PLANE_X]               = {PLANE, "CRTC_X"},
    [PLANE_Y]               = {PLANE, "CRTC_Y"},
    [PLANE_W]               = {PLANE, "CRTC_W"},
    [PLANE_H]               = {PLANE, "CRTC_H"},
    [PLANE_BLEND]           = {PLANE, "pixel blend mode"},
};

struct aml_display {
    struct mp_log *log;
    int fd;
    int pipe;                           // number of the CRTC, for vblank waits
    uint32_t objects[NUM_OBJECTS];
    uint32_t properties[NUM_PROPERTIES];
    uint64_t found[NUM_PROPERTIES];     // the values before any change
    uint64_t premultiplied;             // value of PLANE_BLEND
    drmModeModeInfo *modes;             // same order as caps.modes
    drmModeModeInfo found_mode, mode;
    struct aml_display_caps caps;
    struct aml_display_buffer **buffers;
    int num_buffers;
    struct aml_display_buffer *shown;
    int64_t next_wait;                  // no wait for a refresh before this time
    bool mode_changed;
    bool force_restore;                 // see aml_display_commit_at_close
    bool plane_failed;
};

static int open_card(struct mp_log *log)
{
    for (int n = 0; n < MAX_CARDS; n++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/card%d", n);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        drmVersion *version = drmGetVersion(fd);
        bool ours = version && strcmp(version->name, DRIVER_NAME) == 0;
        mp_verbose(log, "%s: driver %s\n", path, version ? version->name : "unknown");
        drmFreeVersion(version);
        if (ours)
            return fd;
        close(fd);
    }
    return -1;
}

// The CRTCs that can drive the connector, one bit each.
static uint32_t possible_crtcs(struct aml_display *d, const drmModeConnector *c)
{
    uint32_t possible = 0;
    for (int n = 0; n < c->count_encoders; n++) {
        drmModeEncoder *e = drmModeGetEncoder(d->fd, c->encoders[n]);
        if (e)
            possible |= e->possible_crtcs;
        drmModeFreeEncoder(e);
    }
    return possible;
}

static void find_connector(struct aml_display *d, const drmModeRes *res, uint32_t *possible)
{
    for (int n = 0; n < res->count_connectors && !d->objects[CONNECTOR]; n++) {
        drmModeConnector *c = drmModeGetConnector(d->fd, res->connectors[n]);
        if (!c)
            continue;
        if (c->connector_type == DRM_MODE_CONNECTOR_HDMIA &&
            c->connection == DRM_MODE_CONNECTED)
        {
            d->objects[CONNECTOR] = c->connector_id;
            *possible = possible_crtcs(d, c);
            struct aml_mode *modes = talloc_array(d, struct aml_mode, c->count_modes);
            d->modes = talloc_array(d, drmModeModeInfo, c->count_modes);
            d->caps.modes = modes;
            for (int i = 0; i < c->count_modes; i++) {
                drmModeModeInfo *m = &c->modes[i];
                // The driver adds a mode of its own that sends no picture.
                if (strncmp(m->name, "dummy", 5) == 0)
                    continue;
                d->modes[d->caps.num_modes] = *m;
                modes[d->caps.num_modes++] = (struct aml_mode){
                    .w = m->hdisplay,
                    .h = m->vdisplay,
                    .rate = m->vrefresh,
                    .interlaced = m->flags & DRM_MODE_FLAG_INTERLACE,
                };
            }
        }
        drmModeFreeConnector(c);
    }
}

// Read an object's current values, and the ids to change them with.
static void read_properties(struct aml_display *d, enum object object)
{
    static const uint32_t types[] = {
        [CONNECTOR] = DRM_MODE_OBJECT_CONNECTOR,
        [CRTC] = DRM_MODE_OBJECT_CRTC,
        [PLANE] = DRM_MODE_OBJECT_PLANE,
    };
    drmModeObjectProperties *list =
        drmModeObjectGetProperties(d->fd, d->objects[object], types[object]);
    for (int n = 0; list && n < list->count_props; n++) {
        drmModePropertyRes *p = drmModeGetProperty(d->fd, list->props[n]);
        for (int i = 0; p && i < NUM_PROPERTIES; i++) {
            if (property_names[i].object != object || strcmp(property_names[i].name, p->name))
                continue;
            d->properties[i] = p->prop_id;
            d->found[i] = list->prop_values[n];
            for (int e = 0; i == PLANE_BLEND && e < p->count_enums; e++) {
                if (strcmp(p->enums[e].name, "Pre-multiplied") == 0)
                    d->premultiplied = p->enums[e].value;
            }
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(list);
}

// The CRTC the connector is on, or the first possible one if it is off.
static void find_crtc(struct aml_display *d, const drmModeRes *res, uint32_t possible)
{
    uint32_t used = d->found[CONNECTOR_CRTC];
    for (int n = 0; n < res->count_crtcs && !d->objects[CRTC]; n++) {
        if (used ? res->crtcs[n] == used : possible & (1u << n)) {
            d->objects[CRTC] = res->crtcs[n];
            d->pipe = n;
        }
    }
}

static bool is_primary(struct aml_display *d, uint32_t plane)
{
    bool primary = false;
    drmModeObjectProperties *list =
        drmModeObjectGetProperties(d->fd, plane, DRM_MODE_OBJECT_PLANE);
    for (int n = 0; list && n < list->count_props; n++) {
        drmModePropertyRes *p = drmModeGetProperty(d->fd, list->props[n]);
        if (p && strcmp(p->name, "type") == 0)
            primary = list->prop_values[n] == DRM_PLANE_TYPE_PRIMARY;
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(list);
    return primary;
}

// The lowest graphics plane of our CRTC.
static void find_plane(struct aml_display *d)
{
    drmModePlaneRes *res = drmModeGetPlaneResources(d->fd);
    for (int n = 0; res && n < res->count_planes && !d->objects[PLANE]; n++) {
        drmModePlane *p = drmModeGetPlane(d->fd, res->planes[n]);
        bool fits = false;
        for (int i = 0; p && i < p->count_formats; i++)
            fits |= p->formats[i] == DRM_FORMAT_ARGB8888;
        if (fits && (p->possible_crtcs & (1u << d->pipe)) && is_primary(d, p->plane_id))
            d->objects[PLANE] = p->plane_id;
        drmModeFreePlane(p);
    }
    drmModeFreePlaneResources(res);
}

static bool same_timing(const drmModeModeInfo *a, const drmModeModeInfo *b)
{
    return a->clock == b->clock && a->flags == b->flags && a->vscan == b->vscan &&
           a->hdisplay == b->hdisplay && a->hsync_start == b->hsync_start &&
           a->hsync_end == b->hsync_end && a->htotal == b->htotal &&
           a->vdisplay == b->vdisplay && a->vsync_start == b->vsync_start &&
           a->vsync_end == b->vsync_end && a->vtotal == b->vtotal;
}

static bool read_current_mode(struct aml_display *d)
{
    d->caps.current = -1;
    drmModeCrtc *crtc = drmModeGetCrtc(d->fd, d->objects[CRTC]);
    if (!crtc) {
        MP_ERR(d, "Cannot read the display's mode: %s\n", mp_strerror(errno));
        return false;
    }
    if (crtc->mode_valid && d->found[CRTC_ACTIVE]) {
        d->found_mode = d->mode = crtc->mode;
        d->caps.on = true;
        d->caps.fractional = d->found[CONNECTOR_FRACTIONAL];
        // The driver can list a timing twice; aml_mode also takes the first.
        for (int n = 0; n < d->caps.num_modes && d->caps.current < 0; n++) {
            if (same_timing(&d->modes[n], &d->mode))
                d->caps.current = n;
        }
    }
    drmModeFreeCrtc(crtc);
    return true;
}

static bool find_objects(struct aml_display *d)
{
    drmModeRes *res = drmModeGetResources(d->fd);
    if (!res) {
        MP_ERR(d, "Cannot read the display's setup: %s\n", mp_strerror(errno));
        return false;
    }
    uint32_t possible = 0;
    find_connector(d, res, &possible);
    if (d->objects[CONNECTOR]) {
        read_properties(d, CONNECTOR);
        find_crtc(d, res, possible);
    }
    drmModeFreeResources(res);

    if (!d->objects[CONNECTOR] || !d->caps.num_modes) {
        MP_ERR(d, "No display is connected to the HDMI port.\n");
        return false;
    }
    if (!d->objects[CRTC]) {
        MP_ERR(d, "Nothing in the chip can drive the HDMI port.\n");
        return false;
    }
    find_plane(d);
    if (!d->objects[PLANE]) {
        MP_ERR(d, "The display has no graphics plane.\n");
        return false;
    }
    read_properties(d, CRTC);
    read_properties(d, PLANE);
    for (int n = 0; n < NUM_PROPERTIES; n++) {
        if (!d->properties[n] && !property_names[n].optional) {
            MP_ERR(d, "The display driver has no property '%s'.\n", property_names[n].name);
            return false;
        }
    }
    return read_current_mode(d);
}

struct aml_display *aml_display_open(void *ta_parent, struct mp_log *log)
{
    struct aml_display *d = talloc_zero(ta_parent, struct aml_display);
    d->log = log;
    d->fd = open_card(log);
    if (d->fd < 0) {
        MP_ERR(d, "No Amlogic display was found.\n");
        goto error;
    }
    if (!drmIsMaster(d->fd)) {
        MP_ERR(d, "Another program has the display. It must be stopped first.\n");
        goto error;
    }
    if (drmSetClientCap(d->fd, DRM_CLIENT_CAP_ATOMIC, 1)) {
        MP_ERR(d, "The display driver does not take whole changes at once.\n");
        goto error;
    }
    if (!find_objects(d))
        goto error;

    d->caps.hdr10 = d->found[CONNECTOR_HDR_CAP] & HDR_CAP_PQ;
    d->caps.hlg = d->found[CONNECTOR_HDR_CAP] & HDR_CAP_HLG;
    uint64_t dv = d->found[CONNECTOR_DV_CAP];
    d->caps.dv_tv_led = dv & DV_CAP_TV_LED;
    d->caps.dv_player_led = dv & DV_CAP_PLAYER_LED;
    d->caps.dv_2160p60 = dv & DV_CAP_2160P60;
    d->caps.dv_switches = true;
    for (int n = 0; n < AML_NUM_SWITCHES; n++)
        d->caps.dv_switches &= !!d->properties[CRTC_SWITCHES + n];
    d->caps.dv_debug = d->properties[CRTC_DV_DEBUG];
    MP_VERBOSE(d, "Display: %d modes, now %s%s; accepts%s%s%s%s%s SDR\n",
               d->caps.num_modes, d->mode.hdisplay ? d->mode.name : "off",
               d->caps.fractional ? " (1000/1001)" : "", d->caps.hdr10 ? " HDR10," : "",
               d->caps.hlg ? " HLG," : "",
               d->caps.dv_tv_led ? " Dolby Vision (TV-led)," : "",
               d->caps.dv_player_led ? " Dolby Vision (player-led)," : "",
               d->caps.dv_2160p60 ? " Dolby Vision in 2160p60," : "");
    return d;

error:
    aml_display_close(d);
    return NULL;
}

const struct aml_display_caps *aml_display_caps(struct aml_display *d)
{
    return &d->caps;
}

// A property that the driver lacks is left out; only an optional one can be.
static void add(struct aml_display *d, drmModeAtomicReq *req, enum property property,
                uint64_t value)
{
    if (!d->properties[property])
        return;
    drmModeAtomicAddProperty(req, d->objects[property_names[property].object],
                             d->properties[property], value);
}

// The buffer on the whole screen.
static void add_plane(struct aml_display *d, drmModeAtomicReq *req,
                      const struct aml_display_buffer *buf, const drmModeModeInfo *mode)
{
    add(d, req, PLANE_FB, buf->fb_id);
    add(d, req, PLANE_CRTC, d->objects[CRTC]);
    add(d, req, PLANE_SRC_X, 0);
    add(d, req, PLANE_SRC_Y, 0);
    add(d, req, PLANE_SRC_W, (uint64_t)buf->w << 16);
    add(d, req, PLANE_SRC_H, (uint64_t)buf->h << 16);
    add(d, req, PLANE_X, 0);
    add(d, req, PLANE_Y, 0);
    add(d, req, PLANE_W, mode->hdisplay);
    add(d, req, PLANE_H, mode->vdisplay);
    add(d, req, PLANE_BLEND, d->premultiplied);
}

// The plane as it was found. Its picture may be gone with the program that
// made it; the plane is then switched off.
static void add_found_plane(struct aml_display *d, drmModeAtomicReq *req)
{
    drmModeFB *fb = d->found[PLANE_FB] ? drmModeGetFB(d->fd, d->found[PLANE_FB]) : NULL;
    for (int n = PLANE_FB; n < NUM_PROPERTIES; n++)
        add(d, req, n, !fb && (n == PLANE_FB || n == PLANE_CRTC) ? 0 : d->found[n]);
    drmModeFreeFB(fb);
}

// Add the mode, or an output that is off if it has no size.
static bool add_mode(struct aml_display *d, drmModeAtomicReq *req, const drmModeModeInfo *mode,
                     bool fractional, uint32_t *blob)
{
    bool on = mode->hdisplay;
    if (on && drmModeCreatePropertyBlob(d->fd, mode, sizeof(*mode), blob))
        return false;
    add(d, req, CONNECTOR_CRTC, on ? d->objects[CRTC] : 0);
    add(d, req, CONNECTOR_FRACTIONAL, fractional);
    add(d, req, CRTC_MODE, *blob);
    add(d, req, CRTC_ACTIVE, on);
    return true;
}

static bool commit_mode(struct aml_display *d, const drmModeModeInfo *mode, bool fractional,
                        bool force)
{
    uint32_t blob = 0;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    bool ok = req && add_mode(d, req, mode, fractional, &blob);
    if (ok) {
        // The driver takes any value of this property as a yes.
        if (force)
            add(d, req, CONNECTOR_UPDATE, 1);
        // With each mode the driver writes this one's value over its settings
        // hdr_policy and, while Dolby Vision is on, dv_policy. 1: as the film is.
        add(d, req, CRTC_HDR_POLICY, 1);
        if (d->shown)
            add_plane(d, req, d->shown, mode);
        ok = drmModeAtomicCommit(d->fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL) == 0;
    }
    if (ok) {
        d->mode = *mode;
        d->mode_changed = true;
        d->caps.mode_commits++;
        d->caps.on = true;
        d->caps.fractional = fractional;
        MP_INFO(d, "Display mode %s%s\n", mode->name, fractional ? " (1000/1001)" : "");
    } else {
        MP_ERR(d, "Cannot set display mode %s: %s\n", mode->name, mp_strerror(errno));
    }
    if (blob)
        drmModeDestroyPropertyBlob(d->fd, blob);
    drmModeAtomicFree(req);
    return ok;
}

bool aml_display_set_mode(struct aml_display *d, int index, bool fractional)
{
    mp_assert(index >= 0 && index < d->caps.num_modes);
    if (index == d->caps.current && fractional == d->caps.fractional) {
        MP_VERBOSE(d, "The display is in mode %s already.\n", d->mode.name);
        return true;
    }
    if (!commit_mode(d, &d->modes[index], fractional, false))
        return false;
    d->caps.current = index;
    return true;
}

bool aml_display_commit_again(struct aml_display *d)
{
    return d->mode.hdisplay && commit_mode(d, &d->mode, d->caps.fractional, true);
}

void aml_display_commit_at_close(struct aml_display *d)
{
    d->mode_changed = d->force_restore = true;
}

bool aml_display_set_switch(struct aml_display *d, enum aml_display_switch which, int value)
{
    enum property property = CRTC_SWITCHES + which;
    if (!d->properties[property])
        return false;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    bool ok = req;
    if (ok) {
        add(d, req, property, value);
        ok = drmModeAtomicCommit(d->fd, req, 0, NULL) == 0;
    }
    if (ok) {
        MP_VERBOSE(d, "%s = %d\n", property_names[property].name, value);
    } else {
        MP_ERR(d, "Cannot set %s to %d: %s\n", property_names[property].name, value,
               mp_strerror(errno));
    }
    drmModeAtomicFree(req);
    return ok;
}

bool aml_display_send_dv_debug(struct aml_display *d, const char *text)
{
    if (!d->caps.dv_debug)
        return false;
    uint32_t blob = 0;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    // The driver adds the zero at the text's end itself.
    bool ok = req && drmModeCreatePropertyBlob(d->fd, text, strlen(text), &blob) == 0;
    if (ok) {
        add(d, req, CRTC_DV_DEBUG, blob);
        ok = drmModeAtomicCommit(d->fd, req, 0, NULL) == 0;
    }
    if (ok) {
        MP_VERBOSE(d, "dv_debug: %s\n", text);
    } else {
        MP_ERR(d, "Cannot send '%s' to dv_debug: %s\n", text, mp_strerror(errno));
    }
    if (blob)
        drmModeDestroyPropertyBlob(d->fd, blob);
    drmModeAtomicFree(req);
    return ok;
}

int aml_display_get_switch(struct aml_display *d, enum aml_display_switch which)
{
    uint32_t property = d->properties[CRTC_SWITCHES + which];
    if (!property)
        return -1;
    int value = -1;
    drmModeObjectProperties *list =
        drmModeObjectGetProperties(d->fd, d->objects[CRTC], DRM_MODE_OBJECT_CRTC);
    for (int n = 0; list && n < list->count_props; n++) {
        if (list->props[n] == property)
            value = list->prop_values[n];
    }
    drmModeFreeObjectProperties(list);
    return value;
}

bool aml_display_wait_refresh(struct aml_display *d, int64_t *time)
{
    // If the display has stopped, the kernel gives up after 3 s. Waiting that
    // long for each picture would stop the film as well.
    if (!d->caps.on || mp_time_ns() < d->next_wait)
        return false;
    drmVBlank vbl = {
        .request = {
            .type = DRM_VBLANK_RELATIVE | ((d->pipe << DRM_VBLANK_HIGH_CRTC_SHIFT) &
                                           DRM_VBLANK_HIGH_CRTC_MASK),
            .sequence = 1,
        },
    };
    if (drmWaitVBlank(d->fd, &vbl)) {
        MP_WARN(d, "Cannot wait for the display's refresh: %s\n", mp_strerror(errno));
        d->next_wait = mp_time_ns() + MP_TIME_S_TO_NS(NO_WAIT_S);
        return false;
    }
    *time = vbl.reply.tval_sec * INT64_C(1000000000) + vbl.reply.tval_usec * INT64_C(1000);
    return true;
}

static void free_buffer(struct aml_display *d, struct aml_display_buffer *buf)
{
    if (buf->data)
        munmap(buf->data, (size_t)buf->stride * buf->h);
    if (buf->fb_id)
        drmModeRmFB(d->fd, buf->fb_id);
    if (buf->handle)
        drmModeDestroyDumbBuffer(d->fd, buf->handle);
    talloc_free(buf);
}

struct aml_display_buffer *aml_display_new_buffer(struct aml_display *d, int w, int h)
{
    struct aml_display_buffer *buf = talloc_zero(d, struct aml_display_buffer);
    buf->w = w;
    buf->h = h;
    uint32_t pitch = 0;
    uint64_t size = 0, offset = 0;
    if (drmModeCreateDumbBuffer(d->fd, w, h, 32, 0, &buf->handle, &pitch, &size))
        goto error;
    buf->stride = pitch;
    if (drmModeAddFB2(d->fd, w, h, DRM_FORMAT_ARGB8888, (uint32_t[4]){buf->handle},
                      (uint32_t[4]){pitch}, (uint32_t[4]){0}, &buf->fb_id, 0) ||
        drmModeMapDumbBuffer(d->fd, buf->handle, &offset))
        goto error;
    void *data = mmap(NULL, (size_t)pitch * h, PROT_READ | PROT_WRITE, MAP_SHARED,
                      d->fd, offset);
    if (data == MAP_FAILED)
        goto error;
    buf->data = data;
    memset(buf->data, 0, (size_t)pitch * h);
    MP_TARRAY_APPEND(d, d->buffers, d->num_buffers, buf);
    return buf;

error:
    MP_ERR(d, "Cannot create a %dx%d graphics buffer: %s\n", w, h, mp_strerror(errno));
    free_buffer(d, buf);
    return NULL;
}

enum aml_show_result aml_display_show_plane(struct aml_display *d,
                                            struct aml_display_buffer *buf)
{
    int err = ENOMEM;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    if (req) {
        add_plane(d, req, buf, &d->mode);
        err = drmModeAtomicCommit(d->fd, req, DRM_MODE_ATOMIC_NONBLOCK, NULL) ? errno : 0;
        drmModeAtomicFree(req);
    }
    if (!err) {
        d->shown = buf;
        return AML_SHOWN;
    }
    if (err == EBUSY)
        return AML_SHOW_LATER;
    if (!d->plane_failed)
        MP_ERR(d, "Cannot show the graphics: %s\n", mp_strerror(err));
    d->plane_failed = true;
    return AML_SHOW_REFUSED;
}

static void restore(struct aml_display *d)
{
    uint32_t blob = 0;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    bool ok = req;
    if (ok && d->shown)
        add_found_plane(d, req);
    if (ok && d->mode_changed) {
        if (d->force_restore && d->found_mode.hdisplay)
            add(d, req, CONNECTOR_UPDATE, 1);
        add(d, req, CRTC_HDR_POLICY, d->found[CRTC_HDR_POLICY]);
        ok = add_mode(d, req, &d->found_mode, d->found[CONNECTOR_FRACTIONAL], &blob);
    }
    uint32_t flags = d->mode_changed ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0;
    if (ok && drmModeAtomicCommit(d->fd, req, flags, NULL) == 0) {
        MP_VERBOSE(d, "The display is as it was: %s\n",
                   d->found_mode.hdisplay ? d->found_mode.name : "off");
    } else {
        MP_ERR(d, "Cannot put the display back as it was: %s\n", mp_strerror(errno));
    }
    if (blob)
        drmModeDestroyPropertyBlob(d->fd, blob);
    drmModeAtomicFree(req);
}

void aml_display_close(struct aml_display *d)
{
    if (!d)
        return;
    if (d->shown || d->mode_changed)
        restore(d);
    for (int n = 0; n < d->num_buffers; n++)
        free_buffer(d, d->buffers[n]);
    if (d->fd >= 0)
        close(d->fd);
    talloc_free(d);
}
