/*****************************************************************************
 * loudness.h: BS.1770 K-weighting and momentary loudness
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

#ifndef VLC_DSP_LOUDNESS_H
#define VLC_DSP_LOUDNESS_H

#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include "biquad.h"

/* Mirrors AOUT_CHAN_MAX without pulling in the VLC headers. */
#define VLC_DSP_MAX_CHANNELS 9

/*
 * The VLC channel masks (AOUT_CHAN_* in vlc_es.h), repeated so that the DSP
 * library stays free of VLC headers and can be unit-tested on its own.
 * agc.c checks them against the real values at compile time.
 */
#define VLC_DSP_CHAN_CENTER       0x1
#define VLC_DSP_CHAN_LEFT         0x2
#define VLC_DSP_CHAN_RIGHT        0x4
#define VLC_DSP_CHAN_REARCENTER   0x10
#define VLC_DSP_CHAN_REARLEFT     0x20
#define VLC_DSP_CHAN_REARRIGHT    0x40
#define VLC_DSP_CHAN_MIDDLELEFT   0x100
#define VLC_DSP_CHAN_MIDDLERIGHT  0x200
#define VLC_DSP_CHAN_LFE          0x1000

/* BS.1770 offset between mean-square power and LUFS. */
#define VLC_DSP_LUFS_OFFSET (-0.691)
#define VLC_DSP_POWER_EPSILON 1e-20
#define VLC_DSP_LOUDNESS_BLOCKS 4   /* 4 x 100 ms = 400 ms, "momentary" */

/**
 * K-weighting pre-filter (a high shelf then a high-pass) on every channel,
 * with the per-channel weights of BS.1770 (surrounds +1.5 dB, LFE ignored).
 */
typedef struct vlc_dsp_kweight
{
    unsigned channels;
    float weights[VLC_DSP_MAX_CHANNELS];
    vlc_dsp_biquad_coeffs shelf, highpass;
    vlc_dsp_biquad_state st_shelf[VLC_DSP_MAX_CHANNELS];
    vlc_dsp_biquad_state st_highpass[VLC_DSP_MAX_CHANNELS];
} vlc_dsp_kweight;

/**
 * `physical_channels` is the VLC channel mask (AOUT_CHAN_*) of the
 * interleaved stream, used for the channel weights. Pass 0 for an unknown
 * layout, which weights every channel equally.
 */
int  vlc_dsp_kweight_Init(vlc_dsp_kweight *, double fs, unsigned channels,
                          uint32_t physical_channels);

/**
 * Replaces the BS.1770 pre-filter with another shelf/high-pass pair, for
 * tests that reproduce a reference implementation.
 */
void vlc_dsp_kweight_Design(vlc_dsp_kweight *, double fs,
                            double shelf_hz, double shelf_q, double shelf_db,
                            double highpass_hz, double highpass_q);
void vlc_dsp_kweight_Reset(vlc_dsp_kweight *);

/**
 * Writes the weighted sum over channels of the squared K-weighted samples,
 * one value per frame, into `power`. The audio is not modified.
 */
void vlc_dsp_kweight_Power(vlc_dsp_kweight *, const float *in, unsigned frames,
                           float *power);

/** 100 ms blocks of power, read as the mean of the last four (momentary). */
typedef struct vlc_dsp_loudness
{
    unsigned block_len;
    unsigned block_pos;
    unsigned block_count;   /* blocks filled so far, up to 4 */
    unsigned block_idx;
    double acc;
    double blocks[VLC_DSP_LOUDNESS_BLOCKS];
    double lufs;            /* momentary level after the last block */
} vlc_dsp_loudness;

void vlc_dsp_loudness_Init(vlc_dsp_loudness *, double fs);
void vlc_dsp_loudness_Reset(vlc_dsp_loudness *);

/**
 * Accumulates one frame of weighted power. Returns true when a 100 ms block
 * just completed, at which point `lufs` holds the new momentary level. The
 * mean is taken over the blocks actually filled, so a fresh start does not
 * read 6 dB low.
 */
static inline bool vlc_dsp_loudness_Push(vlc_dsp_loudness *l, double power)
{
    l->acc += power;
    if (++l->block_pos < l->block_len)
        return false;

    l->block_pos = 0;
    l->blocks[l->block_idx] = l->acc / l->block_len;
    l->acc = 0.0;
    l->block_idx = (l->block_idx + 1) % VLC_DSP_LOUDNESS_BLOCKS;
    if (l->block_count < VLC_DSP_LOUDNESS_BLOCKS)
        l->block_count++;

    double sum = 0.0;
    for (unsigned i = 0; i < VLC_DSP_LOUDNESS_BLOCKS; i++)
        sum += l->blocks[i];
    const double mean = sum / l->block_count;
    l->lufs = VLC_DSP_LUFS_OFFSET + 10.0 * log10(mean + VLC_DSP_POWER_EPSILON);
    return true;
}

#endif
