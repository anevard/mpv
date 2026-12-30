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

#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#include "aml_aud_cap.h"
#include "common/common.h"
#include "common/msg.h"
#include "misc/bstr.h"

#define AUD_CAP "/sys/class/amhdmitx/amhdmitx0/aud_cap"

// What the driver calls FFmpeg's codecs. DTS is not here: it has two names.
// mpv sends some at 192000 Hz whatever the film has, and that is the right
// speed only for 48000 Hz and its multiples.
static const struct { const char *codec, *format; bool at_192000; } formats[] = {
    {"ac3",    "AC-3",           false},
    {"eac3",   "Dolby_Digital+", true},
    {"truehd", "MAT",            true},
};

// Is this format in the driver's list, with so many channels and this rate?
//   AC-3, 6 ch, 32/44.1/48 kHz, MaxBitRate 640kHz
//   Dolby_Digital+/ATMOS, 8 ch, 44.1/48 kHz, DepValue 0x1
// What comes after the "/" does not matter: a device without Atmos plays the
// E-AC-3 of a film with Atmos too.
static bool is_listed(bstr list, const char *format, int channels, int rate)
{
    while (list.len) {
        bstr line = bstr_getline(list, &list), name, most, rates, one;
        bstr_split_tok(line, ",", &name, &line);
        bstr_split_tok(line, ",", &most, &line);
        bstr_split_tok(line, ",", &rates, &line);
        bstr_split_tok(name, "/", &name, &one);
        if (!bstr_equals0(name, format) || bstrtoll(most, NULL, 10) < channels)
            continue;
        while (rates.len) {
            bstr_split_tok(rates, "/", &one, &rates);
            if (lrint(bstrtod(one, NULL) * 1000) == rate)
                return true;
        }
    }
    return false;
}

const char *aml_aud_cap_ask(struct mp_log *log, const char *codec, int channels,
                            int rate)
{
    unsigned char text[4096];   // the kernel gives a page at the most
    int fd = open(AUD_CAP, O_RDONLY | O_CLOEXEC);
    ssize_t len = fd >= 0 ? read(fd, text, sizeof(text)) : 0;
    if (fd >= 0)
        close(fd);
    bstr list = {text, MPMAX(len, 0)};
    // The driver leaves a 0 behind its line of MPEG-H.
    for (int n = 0; n < list.len; n++)
        text[n] = text[n] ? text[n] : '\n';
    mp_verbose(log, "The device on the HDMI port says that it takes:\n%.*s\n",
               BSTR_P(bstr_strip(list)));

    const char *answer = "";
    bool by_48000 = rate % 48000 == 0;
    if (channels < 1 || rate < 1) {
        // The film does not say what it has.
    } else if (!strcmp(codec, "dts")) {
        // The DTS that is in DTS-HD has six channels at the most, and 48000 Hz
        // if the film has a multiple of it. mpv sends DTS at that or at 44100.
        if ((by_48000 || rate == 44100) &&
            is_listed(list, "DTS", MPMIN(channels, 6), by_48000 ? 48000 : rate))
        {
            answer = by_48000 && is_listed(list, "DTS-HD", channels, rate) ?
                     "dts-hd" : "dts";
        }
    } else {
        for (int n = 0; n < MP_ARRAY_SIZE(formats); n++) {
            if (!strcmp(codec, formats[n].codec) &&
                (by_48000 || !formats[n].at_192000) &&
                is_listed(list, formats[n].format, channels, rate))
                answer = formats[n].codec;
        }
    }
    mp_verbose(log, "%s with %d channels and %d Hz: %s\n", codec, channels, rate,
               answer[0] ? answer : "to be decoded");
    return answer;
}
