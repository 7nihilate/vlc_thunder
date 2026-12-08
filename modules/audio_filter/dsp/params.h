/*****************************************************************************
 * params.h: table-driven binding of filter parameters to aout variables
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

#ifndef VLC_DSP_PARAMS_H
#define VLC_DSP_PARAMS_H

#include <vlc_common.h>
#include <vlc_threads.h>

/**
 * The runtime parameters of an audio filter live as variables on the audio
 * output object (the filter's parent), which is what the GUI writes to. This
 * helper creates the variables, reads their initial values into a plain
 * struct, keeps the struct updated from a single variable callback, and lets
 * the audio thread take a consistent snapshot once per block.
 */

typedef enum vlc_dsp_param_type
{
    VLC_DSP_PARAM_FLOAT,
    VLC_DSP_PARAM_BOOL,
} vlc_dsp_param_type;

typedef struct vlc_dsp_param_desc
{
    const char *name;         /* variable name, e.g. "limiter-ceiling" */
    vlc_dsp_param_type type;
    size_t offset;            /* offsetof(struct my_params, field) */
    float min, max;           /* clamp range (floats only) */
} vlc_dsp_param_desc;

typedef struct vlc_dsp_params
{
    vlc_mutex_t lock;
    vlc_object_t *owner;
    const vlc_dsp_param_desc *desc;
    size_t count;
    void *values;
    unsigned generation;
} vlc_dsp_params;

/**
 * Creates (or inherits) each variable on `owner`, stores its value into
 * `values` and registers the change callback. `values` must outlive the
 * binding.
 */
int vlc_dsp_params_Bind(vlc_dsp_params *, vlc_object_t *owner,
                        const vlc_dsp_param_desc *desc, size_t count,
                        void *values);

/** Unregisters the callbacks. */
void vlc_dsp_params_Unbind(vlc_dsp_params *);

/**
 * Copies the current values into `dst` (same struct type as `values`) and
 * returns a generation counter that changes whenever a value changed.
 */
unsigned vlc_dsp_params_Snapshot(vlc_dsp_params *, void *dst, size_t size);

#endif
