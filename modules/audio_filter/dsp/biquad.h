/*****************************************************************************
 * biquad.h: RBJ biquad sections (transposed direct form II)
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

#ifndef VLC_DSP_BIQUAD_H
#define VLC_DSP_BIQUAD_H

#include <stddef.h>
#include <math.h>

/** Normalised coefficients (a0 = 1). */
typedef struct vlc_dsp_biquad_coeffs
{
    double b0, b1, b2, a1, a2;
} vlc_dsp_biquad_coeffs;

/** Per-channel state of one section. */
typedef struct vlc_dsp_biquad_state
{
    double z1, z2;
} vlc_dsp_biquad_state;

#define VLC_DSP_BUTTERWORTH_Q 0.70710678118654752

/* Recursive state smaller than this is set to zero after a run: 600 dB down,
 * far below anything audible and well above the subnormal range. */
#define VLC_DSP_STATE_FLUSH 1e-30

void vlc_dsp_biquad_Identity(vlc_dsp_biquad_coeffs *);
void vlc_dsp_biquad_Lowpass(vlc_dsp_biquad_coeffs *, double f0, double q,
                            double fs);
void vlc_dsp_biquad_Highpass(vlc_dsp_biquad_coeffs *, double f0, double q,
                             double fs);
void vlc_dsp_biquad_Allpass(vlc_dsp_biquad_coeffs *, double f0, double q,
                            double fs);
void vlc_dsp_biquad_Peak(vlc_dsp_biquad_coeffs *, double f0, double q,
                         double gain_db, double fs);
void vlc_dsp_biquad_HighShelf(vlc_dsp_biquad_coeffs *, double f0, double q,
                              double gain_db, double fs);
void vlc_dsp_biquad_LowShelf(vlc_dsp_biquad_coeffs *, double f0, double q,
                             double gain_db, double fs);

static inline double vlc_dsp_biquad_Tick(const vlc_dsp_biquad_coeffs *c,
                                         vlc_dsp_biquad_state *s, double x)
{
    const double y = c->b0 * x + s->z1;
    s->z1 = c->b1 * x - c->a1 * y + s->z2;
    s->z2 = c->b2 * x - c->a2 * y;
    return y;
}

static inline void vlc_dsp_biquad_Flush(vlc_dsp_biquad_state *s)
{
    if (s->z1 < VLC_DSP_STATE_FLUSH && s->z1 > -VLC_DSP_STATE_FLUSH)
        s->z1 = 0.0;
    if (s->z2 < VLC_DSP_STATE_FLUSH && s->z2 > -VLC_DSP_STATE_FLUSH)
        s->z2 = 0.0;
}

/**
 * Filter `frames` samples of one channel from `src` into `dst` (which may be
 * the same buffer), both read with the given stride (the channel count of an
 * interleaved buffer). The state is flushed to zero if it has decayed below
 * VLC_DSP_STATE_FLUSH.
 */
void vlc_dsp_biquad_Run(const vlc_dsp_biquad_coeffs *, vlc_dsp_biquad_state *,
                        const float *src, float *dst, size_t frames,
                        size_t stride);

#endif
