/*****************************************************************************
 * autolevel.c: loudness-driven automatic gain control with programme gates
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
#include "autolevel.h"
#include "envelope.h"

#define FALL_SECONDS 1.0
#define RISE_SECONDS 8.0
#define MAX_RISE_DB_PER_SECOND 3.0
/* Within this distance of the target, rising goes at half speed. */
#define NEAR_DB 3.0
/* Between the gate and this far below the programme level, rising goes at
 * quarter speed. */
#define SLOW_BELOW_PROGRAMME_DB 10.0
#define SLOW_RISE_DIVISOR 4.0
/* Absolute floor: below this the rise is frozen whatever the programme. */
#define ABSOLUTE_GATE_LUFS (-60.0)
#define GATE_HOLD_SECONDS 0.5
/* The programme level the gate compares against: a slow follower of the
 * momentary level, updated only while the gate is open. */
#define PROGRAMME_SECONDS 4.0
/* Fast acquire: this long after a (re)start, rising is this many times
 * faster. */
#define ACQUIRE_SECONDS 3.0
#define ACQUIRE_FACTOR 4.0
/* Re-arm: after this long below the absolute gate, the next sound is a new
 * programme; after this long gated *with* sound present, the quieter sound
 * is accepted as the new programme. */
#define REARM_SILENCE_SECONDS 5.0
#define REARM_QUIET_SECONDS 2.5

#define RIDER_GATE_WINDOW_SECONDS 0.02
#define RIDER_GATE_HOLD_SECONDS 0.1

static const float gate_release_scale[3] = { 1.0f, 1.0f / 3.0f, 0.0f };

static unsigned RoundU(double v)
{
    return (unsigned)(v + 0.5);
}

void vlc_dsp_autolevel_Init(vlc_dsp_autolevel *al, double fs)
{
    memset(al, 0, sizeof (*al));
    al->fs = fs;
    vlc_dsp_loudness_Init(&al->meter, fs);
    al->block_seconds = al->meter.block_len / fs;
    al->gate_hold_blocks = RoundU(GATE_HOLD_SECONDS / al->block_seconds);
    al->acquire_blocks = RoundU(ACQUIRE_SECONDS / al->block_seconds);
    al->rearm_silence_blocks = RoundU(REARM_SILENCE_SECONDS / al->block_seconds);
    al->rearm_quiet_blocks = RoundU(REARM_QUIET_SECONDS / al->block_seconds);
    al->programme_coeff = 1.0 - exp(-al->block_seconds / PROGRAMME_SECONDS);
    al->rider_window_samples = RoundU(RIDER_GATE_WINDOW_SECONDS * fs);
    if (al->rider_window_samples < 1)
        al->rider_window_samples = 1;
    al->rider_hold_windows =
        RoundU(RIDER_GATE_HOLD_SECONDS / RIDER_GATE_WINDOW_SECONDS);
    vlc_dsp_autolevel_Reset(al);
}

void vlc_dsp_autolevel_Reset(vlc_dsp_autolevel *al)
{
    vlc_dsp_loudness_Reset(&al->meter);
    al->level_lufs = -INFINITY;
    al->programme_lufs = ABSOLUTE_GATE_LUFS;
    al->rearm_pending = true;
    al->acquire_remaining = 0;
    al->silent_blocks = 0;
    al->quiet_blocks = 0;
    al->gate_state = VLC_DSP_GATE_NORMAL;
    al->gate_hold = 0;
    al->rider_acc = 0.0;
    al->rider_pos = 0;
    al->rider_gate_state = VLC_DSP_GATE_NORMAL;
    al->rider_gate_hold = 0;
    al->gain_db = 0.0;
    al->gain_from = al->gain_to = 1.0;
}

/* End of a 100 ms block: update the gate and the gain. */
static void FinishBlock(vlc_dsp_autolevel *al,
                        const vlc_dsp_autolevel_params *p)
{
    const double level = al->meter.lufs;
    al->level_lufs = level;

    /* Gate, against the programme level rather than the target, so a
     * steadily quiet source is still levelled while a pause in it is not. */
    int candidate;
    if (level < ABSOLUTE_GATE_LUFS)
    {
        candidate = VLC_DSP_GATE_FROZEN;
        if (++al->silent_blocks >= al->rearm_silence_blocks)
            al->rearm_pending = true;
    }
    else
    {
        al->silent_blocks = 0;
        if (al->rearm_pending)
        {
            /* A new programme after a reset or a long silence. */
            al->rearm_pending = false;
            al->programme_lufs = level;
            al->acquire_remaining = al->acquire_blocks;
        }
        const double relative = level - al->programme_lufs;
        candidate = relative < p->gate_db ? VLC_DSP_GATE_FROZEN
                  : relative < -SLOW_BELOW_PROGRAMME_DB ? VLC_DSP_GATE_SLOW
                  : VLC_DSP_GATE_NORMAL;
    }
    /* The more active state wins at once; going quieter waits out the hold. */
    if (candidate <= al->gate_state)
    {
        al->gate_state = candidate;
        al->gate_hold = al->gate_hold_blocks;
    }
    else if (al->gate_hold > 0)
        al->gate_hold--;
    else
        al->gate_state = candidate;

    if (level >= ABSOLUTE_GATE_LUFS)
    {
        if (al->gate_state == VLC_DSP_GATE_FROZEN)
        {
            /* Gated with sound present for long enough: this is the
             * programme now, not a pause in it. */
            if (++al->quiet_blocks >= al->rearm_quiet_blocks)
            {
                al->quiet_blocks = 0;
                al->programme_lufs = level;
                al->acquire_remaining = al->acquire_blocks;
                al->gate_state = VLC_DSP_GATE_NORMAL;
            }
        }
        else
        {
            al->quiet_blocks = 0;
            al->programme_lufs += (level - al->programme_lufs)
                                * al->programme_coeff;
        }
    }

    double gain_db = al->gain_db;
    if (!p->enabled)
        gain_db = 0.0;
    else
    {
        /* Time constants scale with the inverse of the speed. */
        const double speed = p->speed > 0.0 ? 1.0 / p->speed : 1.0;
        const double dt = al->block_seconds;
        double desired = p->target_lufs - level;
        if (desired > p->max_boost_db)
            desired = p->max_boost_db;
        if (desired < -p->max_cut_db)
            desired = -p->max_cut_db;

        if (desired < gain_db)
            gain_db += (desired - gain_db)
                     * (1.0 - exp(-dt / (FALL_SECONDS * speed)));
        else if (desired > gain_db && al->gate_state != VLC_DSP_GATE_FROZEN
              && al->rider_gate_state != VLC_DSP_GATE_FROZEN)
        {
            double rate = 1.0 / speed;
            if (al->acquire_remaining > 0)
                rate *= ACQUIRE_FACTOR;
            if (desired - gain_db < NEAR_DB)
                rate *= 0.5;
            if (al->gate_state == VLC_DSP_GATE_SLOW)
                rate /= SLOW_RISE_DIVISOR;
            double step = (desired - gain_db)
                        * (1.0 - exp(-dt * rate / RISE_SECONDS));
            const double cap = MAX_RISE_DB_PER_SECOND * dt
                             * (rate > 1.0 ? rate : 1.0);
            if (step > cap)
                step = cap;
            gain_db += step;
        }
        /* A lowered maximum boost (or cut) applies at once. */
        if (gain_db > p->max_boost_db)
            gain_db = p->max_boost_db;
        if (gain_db < -p->max_cut_db)
            gain_db = -p->max_cut_db;
    }
    if (al->acquire_remaining > 0 && al->gate_state != VLC_DSP_GATE_FROZEN)
        al->acquire_remaining--;

    al->gain_db = gain_db;
    al->gain_from = al->gain_to;
    al->gain_to = vlc_dsp_Db2Lin(gain_db);
}

/* End of a 20 ms rider-gate window. */
static void FinishRiderWindow(vlc_dsp_autolevel *al,
                              const vlc_dsp_autolevel_params *p)
{
    const double power = al->rider_acc / al->rider_window_samples;
    al->rider_acc = 0.0;
    const double level = VLC_DSP_LUFS_OFFSET
                       + 10.0 * log10(power + VLC_DSP_POWER_EPSILON);

    int candidate = VLC_DSP_GATE_NORMAL;
    if (level < ABSOLUTE_GATE_LUFS)
        candidate = VLC_DSP_GATE_FROZEN;
    else if (!al->rearm_pending)
    {
        const double relative = level - al->programme_lufs;
        if (relative < p->gate_db)
            candidate = VLC_DSP_GATE_FROZEN;
        else if (relative < -SLOW_BELOW_PROGRAMME_DB)
            candidate = VLC_DSP_GATE_SLOW;
    }
    if (candidate <= al->rider_gate_state)
    {
        al->rider_gate_state = candidate;
        al->rider_gate_hold = al->rider_hold_windows;
    }
    else if (al->rider_gate_hold > 0)
        al->rider_gate_hold--;
    else
        al->rider_gate_state = candidate;
}

void vlc_dsp_autolevel_Run(vlc_dsp_autolevel *al,
                           const vlc_dsp_autolevel_params *p,
                           const float *power, unsigned frames,
                           float *gain, float *release_scale)
{
    const unsigned block_samples = al->meter.block_len;
    const unsigned rider_window = al->rider_window_samples;

    for (unsigned i = 0; i < frames; i++)
    {
        /* Interpolated across the AGC block. */
        if (gain != NULL)
            gain[i] = (float)(al->gain_from + (al->gain_to - al->gain_from)
                            * ((double)al->meter.block_pos / block_samples));
        if (release_scale != NULL)
            release_scale[i] = gate_release_scale[al->rider_gate_state];

        const double kp = power[i];
        if (vlc_dsp_loudness_Push(&al->meter, kp))
            FinishBlock(al, p);

        al->rider_acc += kp;
        if (++al->rider_pos >= rider_window)
        {
            al->rider_pos = 0;
            FinishRiderWindow(al, p);
        }
    }
}
