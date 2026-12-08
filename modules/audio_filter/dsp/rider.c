/*****************************************************************************
 * rider.c: three-band gain riders (feedback multiband compressor)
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

#include <string.h>
#include "rider.h"
#include "envelope.h"

#define BANDS VLC_DSP_RIDER_BANDS

static const double band_attack_ms[BANDS] = { 30.0, 12.0, 5.0 };
static const double band_release_db_per_second[BANDS] = { 10.0, 20.0, 30.0 };

/* How much the release slows as the rider gain grows: rate scales by
 * (1 + k) / (1 + k g), about 0.8x at +12 dB. */
#define RELEASE_CURVE 0.08
#define RELEASE_STEP_SAMPLES 32
/* More than this far over the threshold (6 dB, a power ratio), the attack
 * runs FAST_ATTACK_FACTOR times faster: a cheap stand-in for a per-band peak
 * limiter that keeps transients in lifted bands off the final limiter. */
#define FAST_ATTACK_OVER 4.0
#define FAST_ATTACK_FACTOR 4.0
/* Released gain above the maximum (after the maximum is lowered) settles
 * back by this fraction per release step rather than jumping. */
#define OVER_MAX_SETTLE (1.0 / 256.0)
#define MIN_RIDER_GAIN 1e-3
#define GAIN_SMOOTHING_SECONDS 0.0002
/* The riders compare a short power envelope, not raw sample peaks, against
 * their thresholds: the mean of x^2 over a few cycles does not depend on
 * where the samples fall. */
#define DETECTOR_SECONDS 0.001
#define FLUSH 1e-30

void vlc_dsp_rider_Init(vlc_dsp_rider *r, double fs, unsigned channels)
{
    memset(r, 0, sizeof (*r));
    r->fs = fs;
    r->channels = channels;
    r->smoothing_coeff = exp(-1.0 / (GAIN_SMOOTHING_SECONDS * fs));
    r->detector_coeff = 1.0 - exp(-1.0 / (DETECTOR_SECONDS * fs));
    for (unsigned b = 0; b < BANDS; b++)
    {
        r->attack[b] = r->attack_q[b] = 1.0;
        r->fast_attack[b] = r->fast_attack_q[b] = 1.0;
        r->output_gain[b] = 1.0;
        r->threshold[b] = 1.0;
    }
    r->max_gain = 1.0;
    vlc_dsp_rider_Reset(r);
}

void vlc_dsp_rider_Reset(vlc_dsp_rider *r)
{
    for (unsigned b = 0; b < BANDS; b++)
    {
        r->detector[b] = 0.0;
        r->g[b] = 1.0;
        r->applied[b] = 1.0;
        r->smoothed[b] = 1.0;
    }
    r->release_countdown = RELEASE_STEP_SAMPLES;
}

void vlc_dsp_rider_SetParams(vlc_dsp_rider *r, const vlc_dsp_rider_params *p)
{
    if (r->have_last && memcmp(&r->last, p, sizeof (*p)) == 0)
        return;
    r->last = *p;
    r->have_last = true;

    double q = p->density;
    if (q < 0.0) q = 0.0;
    if (q > 1.0) q = 1.0;
    const double attack_scale = p->attack_scale > 0.0 ? p->attack_scale : 1.0;
    const double release_scale = p->release_scale > 0.0 ? p->release_scale : 1.0;

    for (unsigned b = 0; b < BANDS; b++)
    {
        const double seconds = (band_attack_ms[b] / 1000.0) * attack_scale;
        r->attack[b] = exp(-1.0 / (seconds * r->fs));
        r->fast_attack[b] = exp(-FAST_ATTACK_FACTOR / (seconds * r->fs));
        r->release_db_per_step[b] = (band_release_db_per_second[b] / release_scale)
                                  * (RELEASE_STEP_SAMPLES / r->fs);
        r->attack_q[b] = pow(r->attack[b], q);
        r->fast_attack_q[b] = pow(r->fast_attack[b], q);
        /* Squared: the detector is a power envelope. */
        const double amplitude = vlc_dsp_Db2Lin(p->threshold_db[b]);
        r->threshold[b] = amplitude * amplitude;
        r->output_gain[b] = vlc_dsp_Db2Lin(p->gain_db[b]);
        /* Keep the applied gain in step with the new exponent. */
        r->applied[b] = pow(r->g[b], q);
    }
    r->q = q;
    r->max_gain = vlc_dsp_Db2Lin(p->max_gain_db);
}

void vlc_dsp_rider_Process(vlc_dsp_rider *r, const float *low,
                           const float *mid, const float *high,
                           unsigned frames, const float *agc_gain,
                           const float *release_scale, float *out)
{
    const unsigned channels = r->channels;
    const float *bands[BANDS] = { low, mid, high };
    const double detector_coeff = r->detector_coeff;
    const double smoothing = r->smoothing_coeff;
    const double q = r->q;
    const double max_gain = r->max_gain;
    unsigned release_countdown_end = r->release_countdown;

    for (unsigned b = 0; b < BANDS; b++)
    {
        const float *band = bands[b];
        const double band_threshold = r->threshold[b];
        const double fast_threshold = band_threshold * FAST_ATTACK_OVER;
        const double attack = r->attack[b];
        const double attack_q = r->attack_q[b];
        const double fast_attack = r->fast_attack[b];
        const double fast_attack_q = r->fast_attack_q[b];
        const double release_db = r->release_db_per_step[b];
        const double band_gain = r->output_gain[b];

        double detector = r->detector[b];
        double g = r->g[b];
        double applied = r->applied[b];
        double smoothed = r->smoothed[b];
        unsigned release_countdown = r->release_countdown;

        for (unsigned i = 0; i < frames; i++)
        {
            const float *frame = band + (size_t)i * channels;

            /* The louder channel: one gain per band, linked. */
            double level = fabs((double)frame[0]);
            for (unsigned c = 1; c < channels; c++)
            {
                const double v = fabs((double)frame[c]);
                if (v > level)
                    level = v;
            }

            /* Rider attack, every sample, in the power domain. */
            const double agc = agc_gain != NULL ? agc_gain[i] : 1.0;
            const double agc_power = agc * agc;
            detector += (level * level - detector) * detector_coeff;
            const double over = detector * agc_power * g * g;
            if (over > band_threshold)
            {
                /* Far over: a transient into a band the rider had lifted. */
                const bool far = over > fast_threshold;
                g *= far ? fast_attack : attack;
                if (g < MIN_RIDER_GAIN)
                    g = MIN_RIDER_GAIN;
                applied *= far ? fast_attack_q : attack_q;
            }

            /* Rider release, every RELEASE_STEP_SAMPLES. */
            if (--release_countdown == 0)
            {
                release_countdown = RELEASE_STEP_SAMPLES;
                const double gate_scale = release_scale != NULL
                                        ? release_scale[i] : 1.0;
                if (g > max_gain)
                    g += (max_gain - g) * OVER_MAX_SETTLE;
                else if (gate_scale > 0.0)
                {
                    const double db = release_db * gate_scale
                                    * (1.0 + RELEASE_CURVE)
                                    / (1.0 + RELEASE_CURVE * g);
                    g *= exp(db * VLC_DSP_LOG_PER_DB);
                    if (g > max_gain)
                        g = max_gain;
                }
                applied = q == 0.0 ? 1.0 : (q == 1.0 ? g : pow(g, q));
            }

            const double wanted = applied * band_gain;
            smoothed = smoothing * smoothed + (1.0 - smoothing) * wanted;
            const float total = (float)(smoothed * agc);

            float *o = out + (size_t)i * channels;
            if (b == 0)
                for (unsigned c = 0; c < channels; c++)
                    o[c] = frame[c] * total;
            else
                for (unsigned c = 0; c < channels; c++)
                    o[c] += frame[c] * total;
        }

        /* Envelopes that decay towards zero in a pause are flushed before
         * they reach the subnormal range. */
        r->detector[b] = detector < FLUSH ? 0.0 : detector;
        r->g[b] = g;
        r->applied[b] = applied;
        r->smoothed[b] = smoothed;
        release_countdown_end = release_countdown;
    }

    r->release_countdown = release_countdown_end;
}
