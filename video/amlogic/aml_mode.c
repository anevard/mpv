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

#include <math.h>
#include <stddef.h>

#include "aml_mode.h"

// Used when the film's rate is unknown or the display cannot show it.
#define FALLBACK_RATE 60
// A higher rate says nothing about the film.
#define HIGHEST_FILM_RATE 1000

static int area(const struct aml_mode *m)
{
    return m->w * m->h;
}

// The film's own size. A film without its black bars has the full size in one
// direction only: 3840x1600 is a 3840x2160 film.
static bool is_size_of(const struct aml_mode *m, int film_w, int film_h)
{
    return (m->w == film_w && m->h >= film_h) ||
           (m->h == film_h && m->w >= film_w);
}

static int find_rate(const struct aml_mode *modes, int num,
                     const struct aml_mode *size, int rate)
{
    for (int n = 0; n < num; n++) {
        if (!modes[n].interlaced && modes[n].w == size->w &&
            modes[n].h == size->h && modes[n].rate == rate)
            return n;
    }
    return -1;
}

// The mode of this size with the film's rate, else with twice that, else -1.
static int find_film_rate(const struct aml_mode *modes, int num,
                          const struct aml_mode *size, int rate)
{
    if (rate <= 0)
        return -1;
    int index = find_rate(modes, num, size, rate);
    return index >= 0 ? index : find_rate(modes, num, size, rate * 2);
}

// Return a mode that has the size to use, or NULL.
static const struct aml_mode *choose_size(const struct aml_mode *modes, int num,
                                          int film_w, int film_h, int rate,
                                          bool max_1080p)
{
    const struct aml_mode *own = NULL, *full_hd = NULL, *largest = NULL;
    for (int n = 0; n < num; n++) {
        const struct aml_mode *m = &modes[n];
        if (m->interlaced)
            continue;
        if (max_1080p && (m->w > 1920 || m->h > 1080))
            continue;
        if (is_size_of(m, film_w, film_h) && (!own || area(m) < area(own)))
            own = m;
        if (m->w == 1920 && m->h == 1080)
            full_hd = m;
        if (!largest || area(m) > area(largest))
            largest = m;
    }

    // A small film gives up its size when only 1920x1080 has its rate.
    bool small = film_w < 1920 && film_h < 1080;
    if (own && full_hd && small &&
        find_film_rate(modes, num, own, rate) < 0 &&
        find_film_rate(modes, num, full_hd, rate) >= 0)
        return full_hd;

    return own ? own : full_hd ? full_hd : largest;
}

static int highest_rate(const struct aml_mode *modes, int num,
                        const struct aml_mode *size)
{
    int best = size - modes;
    for (int n = 0; n < num; n++) {
        if (!modes[n].interlaced && modes[n].w == size->w &&
            modes[n].h == size->h && modes[n].rate > modes[best].rate)
            best = n;
    }
    return best;
}

bool aml_mode_choose(const struct aml_mode *modes, int num_modes,
                     int film_w, int film_h, double film_fps, bool max_1080p,
                     struct aml_mode_choice *out)
{
    // The rate comes from the file and can be anything. NaN fails both tests.
    bool known = film_fps > 0 && film_fps <= HIGHEST_FILM_RATE;
    if (!known)
        film_fps = 0;

    // 23.976, 29.97 and 59.94 are 24, 30 and 60 slowed down by 1000/1001.
    int rate = lrint(film_fps);
    bool fractional = fabs(film_fps * 1001 / 1000 - rate) < fabs(film_fps - rate);

    const struct aml_mode *size =
        choose_size(modes, num_modes, film_w, film_h, rate, max_1080p);
    if (!size)
        return false;

    int index = find_film_rate(modes, num_modes, size, rate);
    if (index < 0)
        index = find_rate(modes, num_modes, size, FALLBACK_RATE);
    if (index < 0)
        index = highest_rate(modes, num_modes, size);

    // Only these modes have a slowed down form.
    fractional &= modes[index].rate % 24 == 0 || modes[index].rate % 30 == 0;

    *out = (struct aml_mode_choice){
        .index = index,
        .fractional = fractional,
    };
    return true;
}

double aml_mode_hz(const struct aml_mode *mode, bool fractional)
{
    return mode->rate * (fractional ? 1000.0 / 1001.0 : 1.0);
}
