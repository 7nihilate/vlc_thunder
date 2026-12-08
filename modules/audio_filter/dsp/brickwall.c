/*****************************************************************************
 * brickwall.c: look-ahead brick-wall limiter core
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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include "brickwall.h"

#define ISP_TAPS    VLC_DSP_BW_ISP_TAPS
#define ISP_PHASES  VLC_DSP_BW_ISP_PHASES
#define ISP_CENTRE  VLC_DSP_BW_ISP_CENTRE
#define ISP_LATENCY VLC_DSP_BW_ISP_LATENCY

#define DSP_PI 3.14159265358979323846

/* The release parameter is the time the fast part takes to give back 90 % of
 * its reduction in decibels, rather than one time constant. */
#define RELEASE_DECADES VLC_DSP_LN10

/* The slow part, in units of the fast part's time constant. CHARGE_RATIO is
 * the time constant on which sustained reduction moves from the fast part to
 * the slow part; RELEASE_SLOPE is how far the slow part recovers, in nepers,
 * per fast time constant. At 80 ms these come to 26 ms and 3 dB/s. */
#define SLOW_CHARGE_RATIO  0.75
#define SLOW_RELEASE_SLOPE 0.012

/* Headroom added to the required reduction, about 0.00001 dB, so rounding
 * in the running sums and the float output cannot land above the ceiling. */
#define GUARD 1e-6

/* Below this a one-pole is heading for denormals. */
#define REDUCTION_SETTLED 1e-9

/* A peak that asks for the reduction already in place restarts the hold. */
#define HOLD_TOLERANCE 1e-9

/* Rebuilding the boxcar sums periodically bounds the drift of the running
 * add/subtract accumulators. */
#define BOX_RESUM_INTERVAL (1u << 16)

/* A sample needs the interpolator when its magnitude times the
 * interpolator's gain bound reaches the ceiling less this margin. */
#define ISP_MARGIN (1.0 + 1e-6)

/*
 * Windowed-sinc interpolation kernels for the three sub-sample phases, each
 * normalised to unity DC gain.
 */
static void BuildIspCoefficients(float *table)
{
    const double half_width = ISP_TAPS / 2;

    for (int phase = 1; phase < ISP_PHASES; phase++)
    {
        const double centre = ISP_CENTRE + (double)phase / ISP_PHASES;
        float *row = table + (phase - 1) * ISP_TAPS;
        double sum = 0.0;

        for (int k = 0; k < ISP_TAPS; k++)
        {
            const double d = k - centre;
            const double sinc = d == 0.0 ? 1.0 : sin(DSP_PI * d) / (DSP_PI * d);
            /* Hamming about the interpolation point, not the buffer. */
            const double window = 0.54 + 0.46 * cos((DSP_PI * d) / half_width);
            const double value = fabs(d) >= half_width ? 0.0 : sinc * window;
            row[k] = (float)value;
            sum += value;
        }
        if (fabs(sum) > 1e-12)
            for (int k = 0; k < ISP_TAPS; k++)
                row[k] = (float)(row[k] / sum);
    }
}

static double IspBound(const float *table)
{
    double bound = 0.0;
    for (int phase = 0; phase < ISP_PHASES - 1; phase++)
    {
        double sum = 0.0;
        for (int k = 0; k < ISP_TAPS; k++)
            sum += fabs(table[phase * ISP_TAPS + k]);
        if (sum > bound)
            bound = sum;
    }
    return bound;
}

static unsigned LookaheadSamples(double fs, double ms)
{
    double samples = floor(ms * fs / 1000.0 + 0.5);
    if (samples < 2.0)
        samples = 2.0;
    return (unsigned)samples;
}

int vlc_dsp_brickwall_Init(vlc_dsp_brickwall *bw, double fs, unsigned channels,
                           uint32_t detect_mask, uint32_t gain_mask,
                           double max_lookahead_ms)
{
    memset(bw, 0, sizeof (*bw));
    bw->fs = fs;
    bw->channels = channels;
    bw->detect_mask = detect_mask;
    bw->gain_mask = gain_mask;

    bw->max_lookahead = LookaheadSamples(fs, max_lookahead_ms);
    bw->lookahead = bw->max_lookahead;
    bw->latency = bw->lookahead - 1 + ISP_LATENCY;

    bw->delay = calloc((size_t)bw->max_lookahead * channels, sizeof (float));
    bw->history = calloc((size_t)channels * ISP_TAPS * 2, sizeof (float));
    bw->isp_countdown = calloc(channels, sizeof (int));
    bw->drive_capacity = bw->max_lookahead - 1 + ISP_LATENCY + 1;
    bw->drive_ring = calloc(bw->drive_capacity, sizeof (double));
    bw->box_capacity = (bw->max_lookahead + 1) / 2;
    if (bw->box_capacity < 1)
        bw->box_capacity = 1;
    bw->envelope_ring = calloc(bw->box_capacity, sizeof (double));
    bw->average_ring = calloc(bw->box_capacity, sizeof (double));

    if (bw->delay == NULL || bw->history == NULL || bw->isp_countdown == NULL
     || bw->drive_ring == NULL || bw->envelope_ring == NULL
     || bw->average_ring == NULL
     || vlc_dsp_runmax_Init(&bw->rmax, bw->max_lookahead) != 0)
    {
        vlc_dsp_brickwall_Destroy(bw);
        return -1;
    }

    BuildIspCoefficients(bw->isp_coeffs);
    bw->isp_bound = IspBound(bw->isp_coeffs);

    bw->ceiling = 1.0;
    bw->drive = 1.0;
    bw->drive_log = 0.0;
    bw->fast_coeff = 1.0;
    bw->box_length = bw->box_capacity;
    bw->loud_level = bw->ceiling / (bw->isp_bound * ISP_MARGIN);

    vlc_dsp_brickwall_Reset(bw);
    return 0;
}

void vlc_dsp_brickwall_Destroy(vlc_dsp_brickwall *bw)
{
    free(bw->delay);
    free(bw->history);
    free(bw->isp_countdown);
    free(bw->drive_ring);
    free(bw->envelope_ring);
    free(bw->average_ring);
    vlc_dsp_runmax_Destroy(&bw->rmax);
    bw->delay = bw->history = NULL;
    bw->isp_countdown = NULL;
    bw->drive_ring = bw->envelope_ring = bw->average_ring = NULL;
}

void vlc_dsp_brickwall_Reset(vlc_dsp_brickwall *bw)
{
    memset(bw->delay, 0, sizeof (float) * bw->max_lookahead * bw->channels);
    memset(bw->history, 0, sizeof (float) * bw->channels * ISP_TAPS * 2);
    bw->delay_pos = 0;
    bw->history_pos = 0;
    for (unsigned i = 0; i < bw->drive_capacity; i++)
        bw->drive_ring[i] = bw->drive_log;
    bw->drive_pos = 0;
    bw->delayed_drive_log = bw->drive_log;
    vlc_dsp_runmax_SetWindow(&bw->rmax, bw->lookahead);
    memset(bw->envelope_ring, 0, sizeof (double) * bw->box_capacity);
    memset(bw->average_ring, 0, sizeof (double) * bw->box_capacity);
    bw->ring_pos = 0;
    bw->envelope_sum = 0.0;
    bw->average_sum = 0.0;
    bw->resum_countdown = BOX_RESUM_INTERVAL;
    bw->fast = bw->slow = bw->sustain = 0.0;
    bw->hold_countdown = 0;
    bw->previous_between = 0.0;
    for (unsigned c = 0; c < bw->channels; c++)
        bw->isp_countdown[c] = ISP_TAPS;
    bw->peak_reduction = 0.0;
}

bool vlc_dsp_brickwall_SetParams(vlc_dsp_brickwall *bw,
                                 const vlc_dsp_brickwall_params *p)
{
    bool reset = false;

    unsigned lookahead = LookaheadSamples(bw->fs, p->lookahead_ms);
    if (lookahead > bw->max_lookahead)
        lookahead = bw->max_lookahead;
    if (lookahead != bw->lookahead)
    {
        bw->lookahead = lookahead;
        bw->latency = lookahead - 1 + ISP_LATENCY;
        reset = true;
    }

    /* The whole kernel spans the look-ahead: two boxcars of half that. */
    unsigned box_length = (lookahead + 1) / 2;
    if (box_length < 1)
        box_length = 1;
    if (box_length > bw->box_capacity)
        box_length = bw->box_capacity;
    if (box_length != bw->box_length)
    {
        bw->box_length = box_length;
        reset = true;
    }

    double ceiling = vlc_dsp_Db2Lin(p->ceiling_db);
    if (ceiling < 0.001)
        ceiling = 0.001;
    if (ceiling > 1.0)
        ceiling = 1.0;
    /* A lower ceiling can make samples already in the interpolator's window
     * loud, so every channel recomputes until they have left it. */
    if (ceiling < bw->ceiling)
        for (unsigned c = 0; c < bw->channels; c++)
            bw->isp_countdown[c] = ISP_TAPS;
    bw->ceiling = ceiling;
    bw->loud_level = ceiling / (bw->isp_bound * ISP_MARGIN);
    bw->isp = p->truepeak;

    double release_s = p->release_ms / 1000.0;
    if (release_s < 0.001)
        release_s = 0.001;
    double fast_tau = (release_s * bw->fs) / RELEASE_DECADES;
    if (fast_tau < 1.0)
        fast_tau = 1.0;
    bw->fast_coeff = exp(-1.0 / fast_tau);
    bw->slow_step = SLOW_RELEASE_SLOPE / fast_tau;
    bw->charge_rate = 1.0 - exp(-1.0 / (fast_tau * SLOW_CHARGE_RATIO));

    double hold_s = p->hold_ms / 1000.0;
    if (hold_s < 0.0)
        hold_s = 0.0;
    bw->hold_samples = (unsigned)floor(hold_s * bw->fs + 0.5);

    /* The drive is ramped to across the next block in Process. The first
     * value sets the starting point, so a drive that was already up when
     * the stream began is not mistaken for a change. */
    double drive = vlc_dsp_Db2Lin(p->input_gain_db);
    if (!bw->drive_known)
    {
        bw->drive = drive;
        bw->drive_log = log(drive);
        bw->drive_known = true;
        reset = true;
    }
    bw->drive_target = drive;

    if (reset)
        vlc_dsp_brickwall_Reset(bw);
    return reset;
}

double vlc_dsp_brickwall_ReadMeter(vlc_dsp_brickwall *bw)
{
    const double db = bw->peak_reduction * VLC_DSP_DB_PER_LOG;
    bw->peak_reduction = 0.0;
    return db;
}

/* Sum of the `length` most recent entries of a ring whose next write goes to
 * `ring_pos`. */
static double SumRecent(const double *ring, unsigned capacity,
                        unsigned ring_pos, unsigned length)
{
    unsigned slot = ring_pos;
    double sum = 0.0;
    for (unsigned i = 0; i < length; i++)
    {
        slot = slot == 0 ? capacity - 1 : slot - 1;
        sum += ring[slot];
    }
    return sum;
}

static void RebuildBoxes(vlc_dsp_brickwall *bw)
{
    bw->envelope_sum = SumRecent(bw->envelope_ring, bw->box_capacity,
                                 bw->ring_pos, bw->box_length);
    bw->average_sum = SumRecent(bw->average_ring, bw->box_capacity,
                                bw->ring_pos, bw->box_length);
}

void vlc_dsp_brickwall_Process(vlc_dsp_brickwall *bw, float *buf,
                               unsigned frames)
{
    const unsigned channels = bw->channels;
    const uint32_t detect_mask = bw->detect_mask;
    const uint32_t gain_mask = bw->gain_mask;
    const double ceiling = bw->ceiling;
    const bool isp_enabled = bw->isp;
    const double loud_level = bw->loud_level;
    const float *isp_coeffs = bw->isp_coeffs;
    const unsigned delay_length = bw->lookahead;
    const unsigned box_capacity = bw->box_capacity;
    const unsigned box_length = bw->box_length;
    const unsigned drive_capacity = bw->drive_capacity;
    /* A change of drive is answered when the sample it was applied to comes
     * out, less the delay of the smoothing kernel, so that the smoothed gain
     * moves when the level does. */
    const unsigned drive_delay =
        bw->latency > box_length - 1 ? bw->latency - (box_length - 1) : 0;
    const double fast_coeff = bw->fast_coeff;
    const double slow_step = bw->slow_step;
    const double charge_rate = bw->charge_rate;
    const unsigned hold_samples = bw->hold_samples;

    float *delay = bw->delay;
    float *history = bw->history;
    double *drive_ring = bw->drive_ring;
    double *envelope_ring = bw->envelope_ring;
    double *average_ring = bw->average_ring;
    int *isp_countdown = bw->isp_countdown;

    unsigned history_pos = bw->history_pos;
    double drive = bw->drive;
    double drive_log = bw->drive_log;
    const double drive_step = frames > 0 ? (bw->drive_target - drive) / frames
                                         : 0.0;
    double peak_reduction = bw->peak_reduction;

    for (unsigned i = 0; i < frames; i++)
    {
        float *frame = buf + (size_t)i * channels;
        const unsigned history_read = history_pos + 1;
        double peak = 0.0;
        double between = 0.0;

        /* Ramp the drive to its new value across the block. */
        const double next_drive = i + 1 == frames ? bw->drive_target
                                                   : drive + drive_step;
        if (next_drive != drive && next_drive > 0.0)
        {
            drive = next_drive;
            drive_log = log(drive);
        }

        for (unsigned c = 0; c < channels; c++)
        {
            const bool gained = (gain_mask >> c) & 1;
            const bool detected = (detect_mask >> c) & 1;
            double sample = frame[c];
            /* A NaN would never raise `peak` and would then poison the
             * running sums for good. */
            if (!(sample == sample))
                sample = 0.0;
            if (gained)
                sample *= drive;

            /* Push into the doubled history ring so the tap loop reads a
             * contiguous run, then take the delayed sample the rest of the
             * algorithm treats as "now". */
            float *ring = history + (size_t)c * ISP_TAPS * 2;
            ring[history_pos] = (float)sample;
            ring[history_pos + ISP_TAPS] = (float)sample;

            const float delayed = ring[history_read + ISP_CENTRE];
            delay[(size_t)bw->delay_pos * channels + c] = delayed;

            if (!detected)
                continue;

            const double magnitude = fabs((double)delayed);
            if (magnitude > peak)
                peak = magnitude;

            /* What the taps see is the sample rounded to single precision. */
            const float stored = ring[history_pos];
            if (stored > loud_level || stored < -loud_level)
                isp_countdown[c] = ISP_TAPS;
            else if (isp_countdown[c] > 0)
                isp_countdown[c]--;

            if (isp_enabled && isp_countdown[c] > 0)
            {
                for (int phase = 0; phase < ISP_PHASES - 1; phase++)
                {
                    const float *coeffs = isp_coeffs + phase * ISP_TAPS;
                    double acc = 0.0;
                    for (int k = 0; k < ISP_TAPS; k++)
                        acc += (double)coeffs[k] * ring[history_read + k];
                    const double interpolated = fabs(acc);
                    if (interpolated > between)
                        between = interpolated;
                }
            }
        }

        history_pos = history_pos + 1 == ISP_TAPS ? 0 : history_pos + 1;

        /* A peak between two samples is shaped by the gain on both of them,
         * so it counts against the one before it and the one after. */
        if (between > peak)
            peak = between;
        if (bw->previous_between > peak)
            peak = bw->previous_between;
        bw->previous_between = between;

        const double required = peak > ceiling ? log(peak / ceiling) + GUARD
                                               : 0.0;
        const double maximum = vlc_dsp_runmax_Push(&bw->rmax, required);

        double fast = bw->fast;
        double slow = bw->slow;

        /* Hand back what a falling drive no longer needs, from the slow part
         * first. If that is more than the audio already in the look-ahead
         * allows, the check against the running maximum below puts the
         * difference straight back. */
        drive_ring[bw->drive_pos] = drive_log;
        unsigned drive_read = bw->drive_pos + drive_capacity - drive_delay;
        if (drive_read >= drive_capacity)
            drive_read -= drive_capacity;
        const double delayed_drive_log = drive_ring[drive_read];
        bw->drive_pos = bw->drive_pos + 1 == drive_capacity ? 0
                                                            : bw->drive_pos + 1;
        if (delayed_drive_log < bw->delayed_drive_log)
        {
            slow -= bw->delayed_drive_log - delayed_drive_log;
            if (slow < 0.0)
            {
                fast += slow;
                slow = 0.0;
                if (fast < 0.0)
                    fast = 0.0;
            }
        }
        bw->delayed_drive_log = delayed_drive_log;

        /* How much of the recent past the programme has spent over the
         * ceiling, 0 to 1. */
        double sustain = bw->sustain;
        sustain += ((maximum > 0.0 ? 1.0 : 0.0) - sustain) * charge_rate;
        if (sustain < REDUCTION_SETTLED)
            sustain = 0.0;
        bw->sustain = sustain;

        /* Reduction the detector is asking for right now moves from the fast
         * part to the slow part. The sum does not change, only how quickly
         * it will come back. */
        if (maximum > slow)
        {
            double moved = (maximum - slow) * charge_rate * sustain;
            if (moved > fast)
                moved = fast;
            fast -= moved;
            slow += moved;
        }

        if (bw->hold_countdown > 0)
            bw->hold_countdown--;
        else
        {
            fast *= fast_coeff;
            if (fast < REDUCTION_SETTLED)
                fast = 0.0;
            slow -= slow_step;
            if (slow < 0.0)
                slow = 0.0;
        }

        /* The hold restarts whenever the detector still asks for at least the
         * reduction in place, equality included. */
        const double envelope = fast + slow;
        if (maximum > 0.0 && maximum >= envelope - HOLD_TOLERANCE)
        {
            if (maximum > envelope)
                fast = maximum - slow;
            bw->hold_countdown = hold_samples;
        }
        bw->fast = fast;
        bw->slow = slow;

        /* Two boxcars in cascade. The slot about to be overwritten is the
         * oldest in the ring; the one leaving a boxcar of box_length is that
         * many writes back. */
        const unsigned ring_pos = bw->ring_pos;
        unsigned evict = ring_pos + box_capacity - box_length;
        if (evict >= box_capacity)
            evict -= box_capacity;

        const double held = fast + slow;
        bw->envelope_sum += held - envelope_ring[evict];
        envelope_ring[ring_pos] = held;

        const double average = bw->envelope_sum / box_length;
        bw->average_sum += average - average_ring[evict];
        average_ring[ring_pos] = average;

        bw->ring_pos = ring_pos + 1 == box_capacity ? 0 : ring_pos + 1;

        if (--bw->resum_countdown == 0)
        {
            bw->resum_countdown = BOX_RESUM_INTERVAL;
            RebuildBoxes(bw);
        }

        const double reduction = bw->average_sum / box_length;
        const float gain = reduction > 0.0 ? (float)exp(-reduction) : 1.0f;
        if (reduction > peak_reduction)
            peak_reduction = reduction;

        const unsigned read_pos = bw->delay_pos + 1 == delay_length
                                ? 0 : bw->delay_pos + 1;
        const float *out = delay + (size_t)read_pos * channels;
        for (unsigned c = 0; c < channels; c++)
            frame[c] = ((gain_mask >> c) & 1) ? out[c] * gain : out[c];

        bw->delay_pos = read_pos;
    }

    bw->history_pos = history_pos;
    bw->drive = drive;
    bw->drive_log = drive_log;
    bw->peak_reduction = peak_reduction;
}

double vlc_dsp_TruePeak(const float *buf, unsigned frames, unsigned channels)
{
    float coeffs[(ISP_PHASES - 1) * ISP_TAPS];
    BuildIspCoefficients(coeffs);

    double peak = 0.0;
    for (unsigned c = 0; c < channels; c++)
    {
        for (unsigned i = 0; i < frames; i++)
        {
            const double v = fabs((double)buf[(size_t)i * channels + c]);
            if (v > peak)
                peak = v;
        }
        /* Interpolate between every pair of samples, padding the ends with
         * zeros. */
        for (unsigned n = 0; n + 1 < frames + ISP_TAPS; n++)
        {
            for (int phase = 0; phase < ISP_PHASES - 1; phase++)
            {
                const float *row = coeffs + phase * ISP_TAPS;
                double acc = 0.0;
                for (int k = 0; k < ISP_TAPS; k++)
                {
                    const long idx = (long)n + k - (ISP_TAPS - 1);
                    if (idx < 0 || idx >= (long)frames)
                        continue;
                    acc += (double)row[k] * buf[(size_t)idx * channels + c];
                }
                if (fabs(acc) > peak)
                    peak = fabs(acc);
            }
        }
    }
    return peak;
}
