/*****************************************************************************
 * rider.h: three-band gain riders (feedback multiband compressor)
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

#ifndef VLC_DSP_RIDER_H
#define VLC_DSP_RIDER_H

#include <stdbool.h>
#include "crossover.h"

/**
 * One gain per band, linked across channels. The rider gain g is compared
 * against the band's threshold at the band's *output* level (feedback), using
 * a 1 ms power envelope of the louder channel:
 *
 *   over  = env(max band^2) * (agc * g)^2 > threshold^2
 *   over  -> g *= attackCoefficient            (every sample)
 *   under -> g rises at a dB/s rate that slows a little as g grows (every
 *            32 samples), up to the band's maximum gain
 *
 * so g settles where the band's peaks sit at the threshold, or at the maximum
 * gain if the band is quieter than that. The gain actually applied is
 *
 *   G = g ^ q,   q = density = 1 - 1/ratio
 *
 * Density 0 is unity in every band, 0.5 is 2:1 above the threshold with half
 * the maximum gain as lift below it, and 1 levels every band to its
 * threshold. The product G * bandGain goes through a 0.2 ms one-pole before
 * it is applied, so the attack steps do not modulate the band audibly.
 */

#define VLC_DSP_RIDER_BANDS VLC_DSP_XOVER_BANDS

typedef struct vlc_dsp_rider_params
{
    double density;         /* 0 .. 1, = 1 - 1/ratio */
    double max_gain_db;     /* upward lift available below the threshold */
    double attack_scale;    /* multiplies the per-band attack times */
    double release_scale;   /* divides the per-band release rates */
    double threshold_db[VLC_DSP_RIDER_BANDS];  /* absolute, dBFS */
    double gain_db[VLC_DSP_RIDER_BANDS];       /* static output gain */
} vlc_dsp_rider_params;

typedef struct vlc_dsp_rider
{
    double fs;
    unsigned channels;

    /* Derived from the parameters */
    double attack[VLC_DSP_RIDER_BANDS], attack_q[VLC_DSP_RIDER_BANDS];
    double fast_attack[VLC_DSP_RIDER_BANDS], fast_attack_q[VLC_DSP_RIDER_BANDS];
    double release_db_per_step[VLC_DSP_RIDER_BANDS];
    double threshold[VLC_DSP_RIDER_BANDS];   /* power domain */
    double output_gain[VLC_DSP_RIDER_BANDS];
    double q, max_gain;
    double detector_coeff, smoothing_coeff;
    vlc_dsp_rider_params last;
    bool have_last;

    /* State */
    double detector[VLC_DSP_RIDER_BANDS];
    double g[VLC_DSP_RIDER_BANDS];
    double applied[VLC_DSP_RIDER_BANDS];
    double smoothed[VLC_DSP_RIDER_BANDS];
    unsigned release_countdown;
} vlc_dsp_rider;

void vlc_dsp_rider_Init(vlc_dsp_rider *, double fs, unsigned channels);
void vlc_dsp_rider_Reset(vlc_dsp_rider *);

/** Recomputes the coefficients if the parameters changed. */
void vlc_dsp_rider_SetParams(vlc_dsp_rider *, const vlc_dsp_rider_params *);

/**
 * Processes `frames` interleaved frames of the three bands and writes their
 * weighted sum into `out` (which may alias one of the band buffers only if it
 * is `low`). `agc_gain` is the linear wideband gain already decided for each
 * frame (NULL for 1), applied to the output and seen by the feedback
 * detector; `release_scale` scales each frame's release (NULL for 1), see
 * autolevel.h.
 */
void vlc_dsp_rider_Process(vlc_dsp_rider *, const float *low,
                           const float *mid, const float *high,
                           unsigned frames, const float *agc_gain,
                           const float *release_scale, float *out);

#endif
