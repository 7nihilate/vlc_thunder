/*****************************************************************************
 * brickwall.h: look-ahead brick-wall limiter core
 *****************************************************************************
 * Copyright (C) 2026 Brett Preston
 *
 * Authors: Brett Preston <46427977+7nihilate@users.noreply.github.com>
 *
 * Ported from the ThunderFox audio enhancer (content/limiter-processor.js).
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

#ifndef VLC_DSP_BRICKWALL_H
#define VLC_DSP_BRICKWALL_H

#include <stdint.h>
#include <stdbool.h>
#include "envelope.h"

/**
 * Look-ahead brickwall limiter with a program-dependent release.
 *
 * The signal is delayed while the gain envelope is computed from samples that
 * have not been heard yet, so the gain is already down by the time a peak
 * arrives. The envelope is built in four steps, all in nepers:
 *
 *   r[n] = max(0, ln(|x[n]| / ceiling))      required reduction, per sample
 *   m[k] = max(r[k .. k + D - 1])            running maximum over the window
 *   e[k] = release(m)[k],  e[k] >= m[k]      hold and two-stage release
 *   g[k] = (w * e)[k]                        smoothing, kernel of support <= D
 *
 * with D the look-ahead in samples, and y[k] = exp(-g[k]) * x[k]. The kernel
 * is non-negative, sums to one and spans at most D samples, so g is a
 * weighted mean of envelope values that each bound r at the output sample:
 * |y| <= ceiling is guaranteed for every detected peak.
 *
 * The reduction is kept in two parts, fast + slow. A new peak is taken up by
 * the fast part, which recovers exponentially; reduction the programme keeps
 * asking for moves across to the slow part, which recovers along a straight
 * line in decibels, so dense material does not pump.
 *
 * With true-peak detection on, |x| is the inter-sample peak from a 12-tap
 * windowed-sinc interpolator at 4x. Its history delay is always applied, so
 * toggling it never changes the latency.
 *
 * Detection is linked over the channels in `detect_mask`; the gain is applied
 * to the channels in `gain_mask`; every channel is delayed by the latency so
 * the stream stays aligned.
 */

#define VLC_DSP_BW_ISP_TAPS    12
#define VLC_DSP_BW_ISP_PHASES  4
#define VLC_DSP_BW_ISP_CENTRE  (VLC_DSP_BW_ISP_TAPS / 2 - 1)
#define VLC_DSP_BW_ISP_LATENCY (VLC_DSP_BW_ISP_TAPS - 1 - VLC_DSP_BW_ISP_CENTRE)

typedef struct vlc_dsp_brickwall_params
{
    double ceiling_db;     /* output ceiling, dB (<= 0) */
    double lookahead_ms;   /* look-ahead; changing it resets the state */
    double release_ms;     /* time for the fast part to give back 90 % */
    double hold_ms;        /* hold before the release starts */
    double input_gain_db;  /* gain ahead of the detector ("drive") */
    bool   truepeak;       /* inter-sample peak detection */
} vlc_dsp_brickwall_params;

typedef struct vlc_dsp_brickwall
{
    double fs;
    unsigned channels;
    uint32_t detect_mask, gain_mask;

    /* Geometry */
    unsigned max_lookahead;    /* allocated delay, samples */
    unsigned lookahead;        /* current look-ahead D (>= 2) */
    unsigned latency;          /* D - 1 + ISP latency */

    /* Derived parameters */
    double ceiling;
    bool   isp;
    double fast_coeff, slow_step, charge_rate;
    unsigned hold_samples;
    double drive, drive_log, drive_target;
    bool   drive_known;
    double loud_level;         /* magnitude above which the interpolator runs */
    double isp_bound;

    /* Delay line: frames of `channels` samples */
    float *delay;
    unsigned delay_pos;

    /* Doubled history ring per channel for the interpolator taps */
    float *history;
    unsigned history_pos;
    int *isp_countdown;        /* per channel */

    /* The drive each sample went in at, until it comes out */
    double *drive_ring;
    unsigned drive_capacity, drive_pos;
    double delayed_drive_log;

    vlc_dsp_runmax rmax;

    /* Two boxcars in cascade (a triangle) */
    double *envelope_ring, *average_ring;
    unsigned box_capacity, box_length, ring_pos;
    double envelope_sum, average_sum;
    unsigned resum_countdown;

    /* Release state */
    double fast, slow, sustain;
    unsigned hold_countdown;
    double previous_between;

    float isp_coeffs[(VLC_DSP_BW_ISP_PHASES - 1) * VLC_DSP_BW_ISP_TAPS];

    /* Meter: deepest reduction since last read, nepers */
    double peak_reduction;
} vlc_dsp_brickwall;

/**
 * Allocates for look-aheads up to `max_lookahead_ms`. Bit c of the masks
 * selects interleaved channel c. Returns 0 on success.
 */
int  vlc_dsp_brickwall_Init(vlc_dsp_brickwall *, double fs, unsigned channels,
                            uint32_t detect_mask, uint32_t gain_mask,
                            double max_lookahead_ms);
void vlc_dsp_brickwall_Destroy(vlc_dsp_brickwall *);

/**
 * Applies a parameter set. Ceiling, release, hold and input gain take effect
 * at once without a glitch. A change of look-ahead moves the delay line and
 * resets the state. Returns true if the state was reset (the caller then has
 * a new pre-roll to trim, see vlc_dsp_brickwall_Latency).
 */
bool vlc_dsp_brickwall_SetParams(vlc_dsp_brickwall *,
                                 const vlc_dsp_brickwall_params *);

/** Clears the delay line and the envelope. */
void vlc_dsp_brickwall_Reset(vlc_dsp_brickwall *);

/** Processes `frames` interleaved frames in place. */
void vlc_dsp_brickwall_Process(vlc_dsp_brickwall *, float *buf, unsigned frames);

/** Delay from input to output, in samples. */
static inline unsigned vlc_dsp_brickwall_Latency(const vlc_dsp_brickwall *bw)
{
    return bw->latency;
}

/** Deepest gain reduction since the last call, in dB (>= 0). */
double vlc_dsp_brickwall_ReadMeter(vlc_dsp_brickwall *);

/**
 * True-peak estimate of an interleaved buffer with the same interpolator as
 * the limiter: the largest |sample| or inter-sample value over all channels.
 * Intended for tests and meters.
 */
double vlc_dsp_TruePeak(const float *buf, unsigned frames, unsigned channels);

#endif
