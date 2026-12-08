/*****************************************************************************
 * crossover.h: three-band Linkwitz-Riley crossover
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

#ifndef VLC_DSP_CROSSOVER_H
#define VLC_DSP_CROSSOVER_H

#include <stdbool.h>
#include "biquad.h"

/**
 * Linkwitz-Riley 4th-order crossovers with allpass compensation:
 *
 *   x -> LP4(f1) -> AP(f2)  = low
 *   x -> HP4(f1) -> LP4(f2) = mid
 *                -> HP4(f2) = high
 *
 * LP4 + HP4 at one frequency is a second-order allpass, so mid + high is
 * HP4(f1) AP(f2), and the low band gets the same AP(f2) to match. The three
 * bands sum to AP(f1) AP(f2): flat magnitude wherever the crossovers sit.
 * 9 biquads per channel.
 */

#define VLC_DSP_XOVER_BANDS   3
#define VLC_DSP_XOVER_MIN_HZ  20.0
#define VLC_DSP_XOVER_MAX_HZ  18000.0

typedef struct vlc_dsp_xover3_state
{
    vlc_dsp_biquad_state lp1[2], hp1[2], ap2, lp2[2], hp2[2];
} vlc_dsp_xover3_state;

typedef struct vlc_dsp_xover3
{
    double fs;
    unsigned channels;
    double f1, f2;               /* where the filters are now */
    double target_f1, target_f2; /* where they are heading */
    bool snap;                   /* no state to disturb: retune at once */
    vlc_dsp_biquad_coeffs lp1, hp1, ap2, lp2, hp2;
    vlc_dsp_xover3_state *st;    /* one per channel */
} vlc_dsp_xover3;

int  vlc_dsp_xover3_Init(vlc_dsp_xover3 *, double fs, unsigned channels,
                         double f1, double f2);
void vlc_dsp_xover3_Destroy(vlc_dsp_xover3 *);

/** Clears the filter state; the next retune snaps instead of gliding. */
void vlc_dsp_xover3_Reset(vlc_dsp_xover3 *);

/**
 * Requests new crossover frequencies. They are clamped, ordered and kept at
 * least a tenth of an octave apart. The filters glide there over the
 * following calls to Split, at most 1/64 octave per 128 frames, which keeps a
 * large move from clicking.
 */
void vlc_dsp_xover3_SetCrossovers(vlc_dsp_xover3 *, double f1, double f2);

/**
 * Splits `frames` interleaved frames of `in` into three interleaved band
 * buffers of the same layout. The bands sum to an allpass of the input.
 */
void vlc_dsp_xover3_Split(vlc_dsp_xover3 *, const float *in, unsigned frames,
                          float *low, float *mid, float *high);

#endif
