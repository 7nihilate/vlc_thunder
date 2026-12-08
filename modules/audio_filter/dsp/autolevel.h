/*****************************************************************************
 * autolevel.h: loudness-driven automatic gain control with programme gates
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

#ifndef VLC_DSP_AUTOLEVEL_H
#define VLC_DSP_AUTOLEVEL_H

#include <stdbool.h>
#include "loudness.h"

/**
 * The AGC rides the level of the whole programme towards a loudness target.
 * It is fed the K-weighted power of the signal (see loudness.h) and produces
 * a linear gain per frame. The gain is only recomputed once per 100 ms
 * block, in dB:
 *
 *   desired = clamp(target - level, -maxCut, +maxBoost)
 *
 * It falls towards a lower `desired` with a ~1 s time constant and rises
 * towards a higher one with ~8 s, at half speed within 3 dB of it and never
 * faster than ~3 dB/s. Rising is what turns pauses and noise up, so it is
 * gated against the *programme* level, a slow (4 s) follower of the momentary
 * level that only moves while the gate is open:
 *
 *   level >= programme - 10 LU               normal
 *   programme + gate <= level < that         rise at quarter speed
 *   level < programme + gate, or < -60 LUFS  rise frozen
 *
 * with the more active state held for 0.5 s. If the level stays gated with
 * sound present for 2.5 s, the quieter sound becomes the programme. The first
 * sound after a reset or 5 s of silence starts a new programme, and for 3 s
 * after that rising is four times faster. The gain is interpolated linearly
 * across each block.
 *
 * A faster copy of the gate (20 ms windows, 100 ms hold, same programme
 * level) is kept for the band riders (rider.h): it scales their release to a
 * third, or freezes it, so they do not lift a pause or a noise floor either.
 * Its frozen state also freezes the AGC's rise.
 */

typedef struct vlc_dsp_autolevel_params
{
    bool   enabled;        /* false: gain stays at 1, the gates still run */
    double target_lufs;    /* -40 .. 0 */
    double max_boost_db;   /* 0 .. 30 */
    double max_cut_db;     /* 0 .. 40 */
    double speed;          /* rate multiplier: 1 = nominal, 4 = four times faster */
    double gate_db;        /* -60 .. 0, relative to the programme level */
} vlc_dsp_autolevel_params;

enum
{
    VLC_DSP_GATE_NORMAL = 0,
    VLC_DSP_GATE_SLOW   = 1,
    VLC_DSP_GATE_FROZEN = 2,
};

typedef struct vlc_dsp_autolevel
{
    double fs;
    double block_seconds;
    unsigned gate_hold_blocks, acquire_blocks;
    unsigned rearm_silence_blocks, rearm_quiet_blocks;
    double programme_coeff;
    unsigned rider_window_samples, rider_hold_windows;

    /* Level */
    vlc_dsp_loudness meter;
    double level_lufs;
    double programme_lufs;
    bool rearm_pending;
    unsigned acquire_remaining, silent_blocks, quiet_blocks;

    /* Gates */
    int gate_state;
    unsigned gate_hold;
    double rider_acc;
    unsigned rider_pos;
    int rider_gate_state;
    unsigned rider_gate_hold;

    /* Gain, dB and the linear ramp across the current block */
    double gain_db;
    double gain_from, gain_to;
} vlc_dsp_autolevel;

void vlc_dsp_autolevel_Init(vlc_dsp_autolevel *, double fs);
void vlc_dsp_autolevel_Reset(vlc_dsp_autolevel *);

/**
 * Consumes `frames` of weighted K power. Writes the linear gain to apply to
 * each frame into `gain`, and the riders' release scale (1, 1/3 or 0) for
 * each frame into `release_scale`; either may be NULL.
 */
void vlc_dsp_autolevel_Run(vlc_dsp_autolevel *,
                           const vlc_dsp_autolevel_params *,
                           const float *power, unsigned frames,
                           float *gain, float *release_scale);

#endif
