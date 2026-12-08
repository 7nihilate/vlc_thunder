/*****************************************************************************
 * envelope.c: running maximum over a sliding window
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
#include "envelope.h"

int vlc_dsp_runmax_Init(vlc_dsp_runmax *rm, unsigned max_window)
{
    if (max_window < 1)
        max_window = 1;
    rm->capacity = max_window;
    rm->values = malloc(sizeof (*rm->values) * max_window);
    rm->indices = malloc(sizeof (*rm->indices) * max_window);
    if (rm->values == NULL || rm->indices == NULL)
    {
        vlc_dsp_runmax_Destroy(rm);
        return -1;
    }
    rm->window = max_window;
    vlc_dsp_runmax_Reset(rm);
    return 0;
}

void vlc_dsp_runmax_Destroy(vlc_dsp_runmax *rm)
{
    free(rm->values);
    free(rm->indices);
    rm->values = NULL;
    rm->indices = NULL;
    rm->capacity = 0;
}

void vlc_dsp_runmax_SetWindow(vlc_dsp_runmax *rm, unsigned window)
{
    if (window < 1)
        window = 1;
    if (window > rm->capacity)
        window = rm->capacity;
    rm->window = window;
    vlc_dsp_runmax_Reset(rm);
}

void vlc_dsp_runmax_Reset(vlc_dsp_runmax *rm)
{
    rm->head = 0;
    rm->count = 0;
    rm->index = 0;
}

double vlc_dsp_runmax_Push(vlc_dsp_runmax *rm, double value)
{
    const unsigned capacity = rm->capacity;
    const uint64_t index = rm->index++;

    /* Anything already queued that is not larger than the new value can
     * never be the window maximum again. */
    while (rm->count > 0)
    {
        unsigned tail = rm->head + rm->count - 1;
        if (tail >= capacity)
            tail -= capacity;
        if (rm->values[tail] <= value)
            rm->count--;
        else
            break;
    }

    unsigned slot = rm->head + rm->count;
    if (slot >= capacity)
        slot -= capacity;
    rm->values[slot] = value;
    rm->indices[slot] = index;
    rm->count++;

    /* Drop whatever has left the window. */
    if (index + 1 >= rm->window)
    {
        const uint64_t oldest = index + 1 - rm->window;
        while (rm->count > 0 && rm->indices[rm->head] < oldest)
        {
            rm->head = (rm->head + 1 == capacity) ? 0 : rm->head + 1;
            rm->count--;
        }
    }

    return rm->values[rm->head];
}
