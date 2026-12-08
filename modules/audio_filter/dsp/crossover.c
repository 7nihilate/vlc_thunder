/*****************************************************************************
 * crossover.c: three-band Linkwitz-Riley crossover
 *****************************************************************************
 * Copyright (C) 2026 Brett Preston
 *
 * Authors: Brett Preston <46427977+7nihilate@users.noreply.github.com>
 *
 * Ported from the ThunderFox audio enhancer (content/dynamics-processor.js).
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program; if not, write to the Free Software Foundation,
 * Inc., 51 Franklin Street, Fifth Floor, Boston MA 02110-1301, USA.
 *****************************************************************************/

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include "crossover.h"

/* The most a crossover moves per 128 frames: 1/64 octave, about six octaves
 * a second at 48 kHz, so the full range takes under two seconds. */
#define GLIDE_OCTAVES_PER_QUANTUM (1.0 / 64.0)
#define GLIDE_QUANTUM 128.0
/* Minimum spacing between the two crossovers, in octaves. */
#define MIN_SPACING_OCTAVES 0.1

static double Clamp(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void Design(vlc_dsp_xover3 *x)
{
    vlc_dsp_biquad_Lowpass(&x->lp1, x->f1, VLC_DSP_BUTTERWORTH_Q, x->fs);
    vlc_dsp_biquad_Highpass(&x->hp1, x->f1, VLC_DSP_BUTTERWORTH_Q, x->fs);
    vlc_dsp_biquad_Allpass(&x->ap2, x->f2, VLC_DSP_BUTTERWORTH_Q, x->fs);
    vlc_dsp_biquad_Lowpass(&x->lp2, x->f2, VLC_DSP_BUTTERWORTH_Q, x->fs);
    vlc_dsp_biquad_Highpass(&x->hp2, x->f2, VLC_DSP_BUTTERWORTH_Q, x->fs);
}

static void Sanitize(double *f1, double *f2)
{
    double a = Clamp(*f1, VLC_DSP_XOVER_MIN_HZ, VLC_DSP_XOVER_MAX_HZ);
    double b = Clamp(*f2, VLC_DSP_XOVER_MIN_HZ, VLC_DSP_XOVER_MAX_HZ);
    if (a > b)
    {
        double t = a;
        a = b;
        b = t;
    }
    const double min_ratio = pow(2.0, MIN_SPACING_OCTAVES);
    if (b < a * min_ratio)
    {
        b = a * min_ratio;
        if (b > VLC_DSP_XOVER_MAX_HZ)
        {
            b = VLC_DSP_XOVER_MAX_HZ;
            a = b / min_ratio;
        }
    }
    *f1 = a;
    *f2 = b;
}

int vlc_dsp_xover3_Init(vlc_dsp_xover3 *x, double fs, unsigned channels,
                        double f1, double f2)
{
    memset(x, 0, sizeof (*x));
    x->fs = fs;
    x->channels = channels;
    x->st = calloc(channels, sizeof (*x->st));
    if (x->st == NULL)
        return -1;
    Sanitize(&f1, &f2);
    x->f1 = x->target_f1 = f1;
    x->f2 = x->target_f2 = f2;
    x->snap = true;
    Design(x);
    return 0;
}

void vlc_dsp_xover3_Destroy(vlc_dsp_xover3 *x)
{
    free(x->st);
    x->st = NULL;
}

void vlc_dsp_xover3_Reset(vlc_dsp_xover3 *x)
{
    memset(x->st, 0, sizeof (*x->st) * x->channels);
    x->snap = true;
}

void vlc_dsp_xover3_SetCrossovers(vlc_dsp_xover3 *x, double f1, double f2)
{
    Sanitize(&f1, &f2);
    x->target_f1 = f1;
    x->target_f2 = f2;
}

/* One block's step of a crossover from `current` towards `target`, capped in
 * octaves. */
static double Glide(double current, double target, double max_octaves)
{
    const double octaves = log2(target / current);
    if (octaves > max_octaves)
        return current * pow(2.0, max_octaves);
    if (octaves < -max_octaves)
        return current / pow(2.0, max_octaves);
    return target;
}

static void Retune(vlc_dsp_xover3 *x, unsigned frames)
{
    if (x->f1 == x->target_f1 && x->f2 == x->target_f2)
    {
        x->snap = false;
        return;
    }
    if (x->snap)
    {
        x->f1 = x->target_f1;
        x->f2 = x->target_f2;
    }
    else
    {
        const double max_octaves =
            GLIDE_OCTAVES_PER_QUANTUM * ((double)frames / GLIDE_QUANTUM);
        x->f1 = Glide(x->f1, x->target_f1, max_octaves);
        x->f2 = Glide(x->f2, x->target_f2, max_octaves);
    }
    x->snap = false;
    Design(x);
}

void vlc_dsp_xover3_Split(vlc_dsp_xover3 *x, const float *in, unsigned frames,
                          float *low, float *mid, float *high)
{
    const unsigned channels = x->channels;

    Retune(x, frames);

    for (unsigned c = 0; c < channels; c++)
    {
        vlc_dsp_xover3_state *s = &x->st[c];
        const float *src = in + c;
        float *lo = low + c, *md = mid + c, *hi = high + c;

        /* Low: LP4(f1) then the AP(f2) that matches mid + high. */
        vlc_dsp_biquad_Run(&x->lp1, &s->lp1[0], src, lo, frames, channels);
        vlc_dsp_biquad_Run(&x->lp1, &s->lp1[1], lo, lo, frames, channels);
        vlc_dsp_biquad_Run(&x->ap2, &s->ap2, lo, lo, frames, channels);

        /* The high side of the first split lands in `hi`, then is split
         * again into mid (LP4(f2)) and high (HP4(f2)). */
        vlc_dsp_biquad_Run(&x->hp1, &s->hp1[0], src, hi, frames, channels);
        vlc_dsp_biquad_Run(&x->hp1, &s->hp1[1], hi, hi, frames, channels);
        vlc_dsp_biquad_Run(&x->lp2, &s->lp2[0], hi, md, frames, channels);
        vlc_dsp_biquad_Run(&x->lp2, &s->lp2[1], md, md, frames, channels);
        vlc_dsp_biquad_Run(&x->hp2, &s->hp2[0], hi, hi, frames, channels);
        vlc_dsp_biquad_Run(&x->hp2, &s->hp2[1], hi, hi, frames, channels);
    }
}
