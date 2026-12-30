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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <alsa/asoundlib.h>

#include "aml_sound.h"
#include "ao.h"
#include "audio/format.h"
#include "common/common.h"
#include "common/msg.h"
#include "misc/bstr.h"
#include "options/m_config.h"
#include "options/m_option.h"

extern const struct m_sub_options ao_conf;

#define CARD_NAME "AML-AUGESOUND"

// The devices that lead to the HDMI port, and their numbers in the mixer's
// control "HDMITX Audio Source Select".
enum { SPDIF_B = 0, TDM_C = 3 };
enum { FROM_SPDIF_B = 1, FROM_TDM_C = 4 };

// The driver's numbers of the formats. Each device has a control of its own for
// them, which it reads when the sound starts.
enum { PCM = 0, AC3 = 2, DTS = 3, EAC3 = 4, DTS_HD = 5, TRUEHD = 7, DTS_HD_MA = 8 };

// DTS-HD has two kinds. mpv packs the one that fits into it, High Resolution,
// into two channels, and Master Audio into eight.
static const struct bitstream {
    int format, channels, device, number;
} bitstreams[] = {
    {AF_FORMAT_S_AC3,    2, SPDIF_B, AC3},
    {AF_FORMAT_S_DTS,    2, SPDIF_B, DTS},
    {AF_FORMAT_S_EAC3,   2, SPDIF_B, EAC3},
    {AF_FORMAT_S_DTSHD,  2, SPDIF_B, DTS_HD},
    {AF_FORMAT_S_DTSHD,  8, TDM_C,   DTS_HD_MA},
    {AF_FORMAT_S_TRUEHD, 8, TDM_C,   TRUEHD},
};

bool aml_sound_is_card(int card)
{
    char *name = NULL;
    bool is_card = snd_card_get_name(card, &name) >= 0 && !strcmp(name, CARD_NAME);
    free(name);
    return is_card;
}

// The number of the card in "surround71:CARD=x,DEV=0" or "hw:x,0". A name
// without a card means ALSA's first one.
static int find_card(const char *name)
{
    bstr args, arg, card = bstr0("0");
    bstr_split_tok(bstr0(name), ":", &arg, &args);
    for (int n = 0; args.len; n++) {
        bstr_split_tok(args, ",", &arg, &args);
        if (bstr_eatstart0(&arg, "CARD=") || (n == 0 && bstrchr(arg, '=') < 0))
            card = arg;
    }
    char *id = bstrto0(NULL, card);
    int number = snd_card_get_index(id);
    talloc_free(id);
    return number;
}

bool aml_sound_is_output(struct mpv_global *global)
{
    struct ao_opts *opts = mp_get_config_group(NULL, global, &ao_conf);
    bstr driver, device;
    bstr_split_tok(bstr0(opts->audio_device), "/", &driver, &device);
    bool is_alsa = bstr_equals0(driver, "alsa");
    const char *name = is_alsa ? bstrto0(opts, device) : "";
    struct m_obj_settings *list = opts->audio_driver_list;
    if (list && list[0].name)
        is_alsa = !strcmp(list[0].name, "alsa") && !list[1].name;
    bool is_output = is_alsa && aml_sound_is_card(find_card(name));
    talloc_free(opts);
    return is_output;
}

// Tell the card that a format comes on this device, and PCM on all others. One
// that was left at a bitstream would make noise of the next PCM.
static bool set_mixer(int card, struct mp_log *log, int device, int number)
{
    const struct { const char *name; int value; } controls[] = {
        {"HDMITX Audio Source Select", device == TDM_C ? FROM_TDM_C : FROM_SPDIF_B},
        {"Audio spdif_b format",       device == SPDIF_B ? number : PCM},
        {"Audio I2S to HDMITX Format", device == TDM_C ? number : PCM},
        {"Audio spdif format",         PCM},
    };
    char name[20];
    snprintf(name, sizeof(name), "hw:%d", card);
    snd_ctl_t *ctl;
    int err = snd_ctl_open(&ctl, name, 0);
    if (err < 0) {
        mp_warn(log, "The mixer of the sound card does not open: %s\n", snd_strerror(err));
        return false;
    }
    bool ok = true;
    for (int n = 0; n < MP_ARRAY_SIZE(controls); n++) {
        // A new one each time: ALSA leaves the control's number in it, which
        // counts for more than the name.
        snd_ctl_elem_value_t *value;
        snd_ctl_elem_value_alloca(&value);
        snd_ctl_elem_value_set_interface(value, SND_CTL_ELEM_IFACE_MIXER);
        snd_ctl_elem_value_set_name(value, controls[n].name);
        snd_ctl_elem_value_set_enumerated(value, 0, controls[n].value);
        err = snd_ctl_elem_write(ctl, value);
        if (err < 0) {
            mp_warn(log, "The mixer does not take %d for '%s': %s\n", controls[n].value,
                    controls[n].name, snd_strerror(err));
            ok = false;
        }
    }
    snd_ctl_close(ctl);
    return ok;
}

bool aml_sound_set(struct aml_sound *s, struct mp_log *log, const char *name,
                   int format, int channels)
{
    *s = (struct aml_sound){.card = find_card(name)};
    if (!aml_sound_is_card(s->card))
        return true;

    if (af_fmt_is_pcm(format)) {
        s->is_set = true;
        set_mixer(s->card, log, SPDIF_B, PCM);
        return true;    // it can still be heard
    }
    for (int n = 0; n < MP_ARRAY_SIZE(bitstreams); n++) {
        const struct bitstream *b = &bitstreams[n];
        if (b->format == format && b->channels == channels) {
            s->is_set = true;
            snprintf(s->device, sizeof(s->device), "hw:CARD=%d,DEV=%d", s->card, b->device);
            return set_mixer(s->card, log, b->device, b->number);
        }
    }
    mp_warn(log, "The sound card cannot send %s with %d channels.\n",
            af_fmt_to_str(format), channels);
    return false;
}

void aml_sound_unset(struct aml_sound *s, struct mp_log *log)
{
    if (s->is_set)
        set_mixer(s->card, log, SPDIF_B, PCM);
    *s = (struct aml_sound){0};
}
