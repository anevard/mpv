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

#include <string.h>

#include "aml_signal.h"
#include "aml_sysfs.h"
#include "common/msg.h"
#include "misc/bstr.h"
#include "mpv_talloc.h"

// 0: every film goes out as the best that the display takes, so SDR becomes
// HDR10. 1: as the film is.
#define HDR_POLICY "/sys/module/aml_media/parameters/hdr_policy"
// 0: HDR stays HDR if the display takes it. 1: it always becomes SDR.
#define HDR_MODE "/sys/module/aml_media/parameters/hdr_mode"
// 1: SDR becomes HDR10 if the display takes it. 0: it stays SDR.
#define SDR_MODE "/sys/module/aml_media/parameters/sdr_mode"

// The peak in nits that the curves from HDR to SDR are made for: that of HDR10,
// and that of HDR10+, used if the display names no peak of its own.
#define HDR10_PEAK "/sys/module/aml_media/parameters/panell"
#define HDR10PLUS_PEAK "/sys/module/aml_media/parameters/customer_panel_lumin"
// Chosen by eye on an SDR display, where the driver's own 400 and 380 look dull.
#define SDR_PEAK "200"

// What leaves the port, one property a line: mode, depth, HDR or SDR and more.
#define PORT "/sys/class/amhdmitx/amhdmitx0/config"
#define DISPLAY_HDR "/sys/class/amhdmitx/amhdmitx0/hdr_cap"

// The port changes between SDR and HDR only after a film's first pictures.
#define SETTLED_AFTER 100

struct aml_signal {
    struct mp_log *log;
    int wait;           // so many pictures until the port is looked at, 0: not at all
};

struct aml_signal *aml_signal_start(void *ta_parent, struct mp_log *log,
                                    struct aml_sysfs *s, bool force_sdr)
{
    struct aml_signal *signal = talloc_zero(ta_parent, struct aml_signal);
    signal->log = log;
    // Another player may have left any value behind.
    aml_sysfs_set(s, HDR_POLICY, "1");
    aml_sysfs_set(s, HDR_MODE, force_sdr ? "1" : "0");
    aml_sysfs_set(s, SDR_MODE, "0");
    // They count only where HDR becomes SDR.
    aml_sysfs_set(s, HDR10_PEAK, SDR_PEAK);
    aml_sysfs_set(s, HDR10PLUS_PEAK, SDR_PEAK);

    char *hdr = aml_sysfs_get(signal, DISPLAY_HDR);
    if (hdr && strstr(hdr, "HDR10Plus Supported: 1"))
        MP_VERBOSE(signal, "The display takes HDR10+.\n");
    talloc_free(hdr);
    return signal;
}

void aml_signal_changed(struct aml_signal *signal)
{
    signal->wait = SETTLED_AFTER;
}

void aml_signal_picture(struct aml_signal *signal)
{
    if (!signal->wait || --signal->wait)
        return;
    char *port = aml_sysfs_get(signal, PORT);
    char *line = talloc_strdup(signal, "");
    for (bstr rest = bstr0(port); rest.len;) {
        bstr property = bstr_strip(bstr_getline(rest, &rest));
        line = talloc_asprintf_append(line, "%s%.*s", line[0] ? ", " : "", BSTR_P(property));
    }
    MP_INFO(signal, "The HDMI port sends %s\n", line[0] ? line : "what the driver does not tell");
    talloc_free(line);
    talloc_free(port);
}
