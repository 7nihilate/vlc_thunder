/*****************************************************************************
 * envelope.h: small dynamics helpers (dB conversion, running maximum)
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

#ifndef VLC_DSP_ENVELOPE_H
#define VLC_DSP_ENVELOPE_H

#include <stdint.h>
#include <stdbool.h>
#include <math.h>

#define VLC_DSP_LN10 2.30258509299404568402

/** Natural log of the gain for a value in dB. */
#define VLC_DSP_LOG_PER_DB (VLC_DSP_LN10 / 20.0)
#define VLC_DSP_DB_PER_LOG (20.0 / VLC_DSP_LN10)

static inline double vlc_dsp_Db2Lin(double db)
{
    return exp(db * VLC_DSP_LOG_PER_DB);
}

static inline double vlc_dsp_Lin2Db(double lin)
{
    if (lin < 1e-30)
        lin = 1e-30;
    return 20.0 * log10(lin);
}

/** One-pole coefficient for a time constant in seconds: exp(-1/(fs*tau)). */
static inline double vlc_dsp_OnePoleCoeff(double fs, double tau_s)
{
    if (!(tau_s > 0.0))
        return 0.0;
    return exp(-1.0 / (fs * tau_s));
}

/**
 * Sliding-window maximum with a monotonic deque: amortised O(1) per sample
 * instead of O(window). Indices are 64-bit so they never wrap during
 * playback.
 */
typedef struct vlc_dsp_runmax
{
    double *values;
    uint64_t *indices;
    unsigned capacity;
    unsigned head;
    unsigned count;
    unsigned window;
    uint64_t index;
} vlc_dsp_runmax;

/** Allocates for windows up to `max_window` samples (>= 1). */
int vlc_dsp_runmax_Init(vlc_dsp_runmax *, unsigned max_window);
void vlc_dsp_runmax_Destroy(vlc_dsp_runmax *);

/** Sets the window length (1 .. max_window) and clears the history. */
void vlc_dsp_runmax_SetWindow(vlc_dsp_runmax *, unsigned window);
void vlc_dsp_runmax_Reset(vlc_dsp_runmax *);

/** Pushes one value and returns the maximum of the last `window` pushes. */
double vlc_dsp_runmax_Push(vlc_dsp_runmax *, double value);

#endif
