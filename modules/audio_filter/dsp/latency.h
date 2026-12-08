/*****************************************************************************
 * latency.h: hide a filter's processing delay from the audio timeline
 *****************************************************************************
 * Copyright (C) 2026 Brett Preston
 *
 * Authors: Brett Preston <46427977+7nihilate@users.noreply.github.com>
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

#ifndef VLC_DSP_LATENCY_H
#define VLC_DSP_LATENCY_H

#include <vlc_common.h>
#include <vlc_block.h>
#include <vlc_tick.h>

/**
 * An audio filter with a look-ahead outputs every sample D frames after it
 * came in, and the aout has no way to be told about that delay. Dropping the
 * first D output frames (the pre-roll, mostly zeros from the empty delay
 * line) and keeping the timestamps keeps the output aligned with the input,
 * at the cost of the first D frames after a start or a flush. The tail still
 * inside the delay line comes out when the chain is drained.
 */
typedef struct vlc_dsp_latency
{
    unsigned pending;      /* frames of pre-roll still to drop */
    bool started;          /* anything processed since the last reset */
    vlc_tick_t end_pts;    /* where the next block would start */
} vlc_dsp_latency;

static inline void vlc_dsp_latency_Reset(vlc_dsp_latency *l, unsigned delay)
{
    l->pending = delay;
    l->started = false;
    l->end_pts = VLC_TICK_INVALID;
}

/**
 * Call after processing `block` in place. Drops whatever pre-roll remains.
 * Returns the trimmed block, or NULL (released) if nothing is left.
 */
static inline block_t *vlc_dsp_latency_Trim(vlc_dsp_latency *l, block_t *block,
                                            unsigned channels, unsigned rate)
{
    l->started = true;
    if (block->i_pts != VLC_TICK_INVALID)
        l->end_pts = block->i_pts
                   + vlc_tick_from_samples(block->i_nb_samples, rate);

    if (l->pending == 0)
        return block;

    unsigned drop = block->i_nb_samples;
    if (drop > l->pending)
        drop = l->pending;
    l->pending -= drop;

    if (drop == block->i_nb_samples)
    {
        block_Release(block);
        return NULL;
    }

    const size_t bytes = (size_t)drop * channels * sizeof (float);
    block->p_buffer += bytes;
    block->i_buffer -= bytes;
    block->i_nb_samples -= drop;
    if (block->i_pts != VLC_TICK_INVALID)
        block->i_pts += vlc_tick_from_samples(drop, rate);
    block->i_length = vlc_tick_from_samples(block->i_nb_samples, rate);
    return block;
}

/**
 * A block of `delay` zero frames, timestamped to follow the last trimmed
 * block, to push through the filter on drain so the delayed tail comes out.
 * NULL if nothing was processed since the last reset.
 */
static inline block_t *vlc_dsp_latency_Tail(const vlc_dsp_latency *l,
                                            unsigned delay, unsigned channels,
                                            unsigned rate)
{
    if (!l->started || delay == 0)
        return NULL;

    block_t *block = block_Alloc((size_t)delay * channels * sizeof (float));
    if (unlikely(block == NULL))
        return NULL;
    memset(block->p_buffer, 0, block->i_buffer);
    block->i_nb_samples = delay;
    block->i_pts = l->end_pts;
    block->i_dts = l->end_pts;
    block->i_length = vlc_tick_from_samples(delay, rate);
    return block;
}

#endif
