/*****************************************************************************
 * params.c: table-driven binding of filter parameters to aout variables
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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <assert.h>
#include <string.h>
#include <vlc_common.h>
#include <vlc_variables.h>

#include "params.h"

static float Clamp(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void Store(vlc_dsp_params *p, const vlc_dsp_param_desc *d,
                  vlc_value_t val)
{
    char *field = (char *)p->values + d->offset;
    switch (d->type)
    {
        case VLC_DSP_PARAM_FLOAT:
            *(float *)field = Clamp(val.f_float, d->min, d->max);
            break;
        case VLC_DSP_PARAM_BOOL:
            *(bool *)field = val.b_bool;
            break;
    }
}

static int Callback(vlc_object_t *obj, char const *name,
                    vlc_value_t oldval, vlc_value_t newval, void *data)
{
    VLC_UNUSED(obj); VLC_UNUSED(oldval);
    vlc_dsp_params *p = data;

    for (size_t i = 0; i < p->count; i++)
    {
        const vlc_dsp_param_desc *d = &p->desc[i];
        if (strcmp(d->name, name) != 0)
            continue;
        vlc_mutex_lock(&p->lock);
        Store(p, d, newval);
        p->generation++;
        vlc_mutex_unlock(&p->lock);
        break;
    }
    return VLC_SUCCESS;
}

int vlc_dsp_params_Bind(vlc_dsp_params *p, vlc_object_t *owner,
                        const vlc_dsp_param_desc *desc, size_t count,
                        void *values)
{
    vlc_mutex_init(&p->lock);
    p->owner = owner;
    p->desc = desc;
    p->count = count;
    p->values = values;
    p->generation = 1;

    for (size_t i = 0; i < count; i++)
    {
        const vlc_dsp_param_desc *d = &desc[i];
        vlc_value_t val;
        switch (d->type)
        {
            case VLC_DSP_PARAM_FLOAT:
                val.f_float = var_CreateGetFloat(owner, d->name);
                break;
            case VLC_DSP_PARAM_BOOL:
                val.b_bool = var_CreateGetBool(owner, d->name);
                break;
            default:
                vlc_assert_unreachable();
        }
        Store(p, d, val);
        var_AddCallback(owner, d->name, Callback, p);
    }
    return VLC_SUCCESS;
}

void vlc_dsp_params_Unbind(vlc_dsp_params *p)
{
    for (size_t i = 0; i < p->count; i++)
        var_DelCallback(p->owner, p->desc[i].name, Callback, p);
}

unsigned vlc_dsp_params_Snapshot(vlc_dsp_params *p, void *dst, size_t size)
{
    vlc_mutex_lock(&p->lock);
    memcpy(dst, p->values, size);
    const unsigned generation = p->generation;
    vlc_mutex_unlock(&p->lock);
    return generation;
}
