/*****************************************************************************
 * biquad.c: RBJ biquad sections (transposed direct form II)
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

#include "biquad.h"

#define DSP_PI 3.14159265358979323846

/* Cutoffs are kept below Nyquist; the RBJ formulas blow up at it. */
static double Omega(double f0, double fs)
{
    double ratio = f0 / fs;
    if (!(ratio > 0.0))
        ratio = 1e-6;
    if (ratio > 0.4999)
        ratio = 0.4999;
    return 2.0 * DSP_PI * ratio;
}

void vlc_dsp_biquad_Identity(vlc_dsp_biquad_coeffs *c)
{
    c->b0 = 1.0;
    c->b1 = c->b2 = c->a1 = c->a2 = 0.0;
}

void vlc_dsp_biquad_Lowpass(vlc_dsp_biquad_coeffs *c, double f0, double q,
                            double fs)
{
    const double w0 = Omega(f0, fs);
    const double cs = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    c->b0 = ((1.0 - cs) / 2.0) / a0;
    c->b1 = (1.0 - cs) / a0;
    c->b2 = c->b0;
    c->a1 = (-2.0 * cs) / a0;
    c->a2 = (1.0 - alpha) / a0;
}

void vlc_dsp_biquad_Highpass(vlc_dsp_biquad_coeffs *c, double f0, double q,
                             double fs)
{
    const double w0 = Omega(f0, fs);
    const double cs = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    c->b0 = ((1.0 + cs) / 2.0) / a0;
    c->b1 = -(1.0 + cs) / a0;
    c->b2 = c->b0;
    c->a1 = (-2.0 * cs) / a0;
    c->a2 = (1.0 - alpha) / a0;
}

void vlc_dsp_biquad_Allpass(vlc_dsp_biquad_coeffs *c, double f0, double q,
                            double fs)
{
    const double w0 = Omega(f0, fs);
    const double cs = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    c->b0 = (1.0 - alpha) / a0;
    c->b1 = (-2.0 * cs) / a0;
    c->b2 = 1.0;
    c->a1 = (-2.0 * cs) / a0;
    c->a2 = (1.0 - alpha) / a0;
}

void vlc_dsp_biquad_Peak(vlc_dsp_biquad_coeffs *c, double f0, double q,
                         double gain_db, double fs)
{
    const double A = pow(10.0, gain_db / 40.0);
    const double w0 = Omega(f0, fs);
    const double cs = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha / A;
    c->b0 = (1.0 + alpha * A) / a0;
    c->b1 = (-2.0 * cs) / a0;
    c->b2 = (1.0 - alpha * A) / a0;
    c->a1 = (-2.0 * cs) / a0;
    c->a2 = (1.0 - alpha / A) / a0;
}

void vlc_dsp_biquad_HighShelf(vlc_dsp_biquad_coeffs *c, double f0, double q,
                              double gain_db, double fs)
{
    const double A = pow(10.0, gain_db / 40.0);
    const double w0 = Omega(f0, fs);
    const double cs = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double root = 2.0 * sqrt(A) * alpha;
    const double a0 = (A + 1.0) - (A - 1.0) * cs + root;
    c->b0 = (A * ((A + 1.0) + (A - 1.0) * cs + root)) / a0;
    c->b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cs)) / a0;
    c->b2 = (A * ((A + 1.0) + (A - 1.0) * cs - root)) / a0;
    c->a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cs)) / a0;
    c->a2 = ((A + 1.0) - (A - 1.0) * cs - root) / a0;
}

void vlc_dsp_biquad_LowShelf(vlc_dsp_biquad_coeffs *c, double f0, double q,
                             double gain_db, double fs)
{
    const double A = pow(10.0, gain_db / 40.0);
    const double w0 = Omega(f0, fs);
    const double cs = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double root = 2.0 * sqrt(A) * alpha;
    const double a0 = (A + 1.0) + (A - 1.0) * cs + root;
    c->b0 = (A * ((A + 1.0) - (A - 1.0) * cs + root)) / a0;
    c->b1 = (2.0 * A * ((A - 1.0) - (A + 1.0) * cs)) / a0;
    c->b2 = (A * ((A + 1.0) - (A - 1.0) * cs - root)) / a0;
    c->a1 = (-2.0 * ((A - 1.0) + (A + 1.0) * cs)) / a0;
    c->a2 = ((A + 1.0) + (A - 1.0) * cs - root) / a0;
}

void vlc_dsp_biquad_Run(const vlc_dsp_biquad_coeffs *c,
                        vlc_dsp_biquad_state *s,
                        const float *src, float *dst, size_t frames,
                        size_t stride)
{
    const double b0 = c->b0, b1 = c->b1, b2 = c->b2, a1 = c->a1, a2 = c->a2;
    double z1 = s->z1, z2 = s->z2;

    for (size_t i = 0; i < frames; i++)
    {
        const double x = src[i * stride];
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        dst[i * stride] = (float)y;
    }

    s->z1 = z1;
    s->z2 = z2;
    vlc_dsp_biquad_Flush(s);
}
