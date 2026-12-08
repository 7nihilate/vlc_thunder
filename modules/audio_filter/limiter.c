/*****************************************************************************
 * limiter.c: look-ahead brick-wall peak limiter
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

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_aout.h>
#include <vlc_filter.h>
#include <vlc_block.h>

#include "dsp/brickwall.h"
#include "dsp/params.h"
#include "dsp/latency.h"

#define MAX_LOOKAHEAD_MS 20.0

struct limiter_params
{
    float ceiling;
    float lookahead;
    float release;
    float hold;
    float input_gain;
    bool  truepeak;
};

typedef struct
{
    vlc_dsp_params binding;
    struct limiter_params params;
    unsigned generation;

    vlc_dsp_brickwall bw;
    vlc_dsp_latency latency;
    unsigned channels;
    unsigned rate;
} filter_sys_t;

static const vlc_dsp_param_desc limiter_desc[] =
{
    { "limiter-ceiling",    VLC_DSP_PARAM_FLOAT,
      offsetof(struct limiter_params, ceiling),    -12.f,   0.f },
    { "limiter-lookahead",  VLC_DSP_PARAM_FLOAT,
      offsetof(struct limiter_params, lookahead),    1.f,  MAX_LOOKAHEAD_MS },
    { "limiter-release",    VLC_DSP_PARAM_FLOAT,
      offsetof(struct limiter_params, release),      5.f, 1000.f },
    { "limiter-hold",       VLC_DSP_PARAM_FLOAT,
      offsetof(struct limiter_params, hold),         0.f,  50.f },
    { "limiter-input-gain", VLC_DSP_PARAM_FLOAT,
      offsetof(struct limiter_params, input_gain),   0.f,  24.f },
    { "limiter-truepeak",   VLC_DSP_PARAM_BOOL,
      offsetof(struct limiter_params, truepeak),     0.f,   1.f },
};

static void ApplyParams(filter_t *filter, filter_sys_t *sys)
{
    const vlc_dsp_brickwall_params p =
    {
        .ceiling_db    = sys->params.ceiling,
        .lookahead_ms  = sys->params.lookahead,
        .release_ms    = sys->params.release,
        .hold_ms       = sys->params.hold,
        .input_gain_db = sys->params.input_gain,
        .truepeak      = sys->params.truepeak,
    };
    if (vlc_dsp_brickwall_SetParams(&sys->bw, &p))
    {
        /* The delay line moved: a new pre-roll to hide. */
        vlc_dsp_latency_Reset(&sys->latency, vlc_dsp_brickwall_Latency(&sys->bw));
        msg_Dbg(filter, "limiter latency: %u samples (%.1f ms)",
                vlc_dsp_brickwall_Latency(&sys->bw),
                1000.0 * vlc_dsp_brickwall_Latency(&sys->bw) / sys->rate);
    }
}

static block_t *Process(filter_t *filter, block_t *block)
{
    filter_sys_t *sys = filter->p_sys;

    const unsigned generation =
        vlc_dsp_params_Snapshot(&sys->binding, &sys->params, sizeof sys->params);
    if (generation != sys->generation)
    {
        sys->generation = generation;
        ApplyParams(filter, sys);
    }

    vlc_dsp_brickwall_Process(&sys->bw, (float *)block->p_buffer,
                              block->i_nb_samples);
    return vlc_dsp_latency_Trim(&sys->latency, block, sys->channels, sys->rate);
}

static void Flush(filter_t *filter);

static block_t *Drain(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    const unsigned delay = vlc_dsp_brickwall_Latency(&sys->bw);

    block_t *tail = vlc_dsp_latency_Tail(&sys->latency, delay, sys->channels,
                                         sys->rate);
    if (tail == NULL)
        return NULL;
    vlc_dsp_brickwall_Process(&sys->bw, (float *)tail->p_buffer, delay);
    tail = vlc_dsp_latency_Trim(&sys->latency, tail, sys->channels, sys->rate);
    Flush(filter);
    return tail;
}

static void Flush(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    vlc_dsp_brickwall_Reset(&sys->bw);
    vlc_dsp_latency_Reset(&sys->latency, vlc_dsp_brickwall_Latency(&sys->bw));
}

static void Close(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    vlc_dsp_params_Unbind(&sys->binding);
    vlc_dsp_brickwall_Destroy(&sys->bw);
    free(sys);
}

static int Open(vlc_object_t *obj)
{
    filter_t *filter = (filter_t *)obj;
    vlc_object_t *aout = vlc_object_parent(filter);

    filter_sys_t *sys = calloc(1, sizeof (*sys));
    if (unlikely(sys == NULL))
        return VLC_ENOMEM;

    sys->channels = aout_FormatNbChannels(&filter->fmt_in.audio);
    sys->rate = filter->fmt_in.audio.i_rate;
    if (sys->channels == 0 || sys->rate == 0)
    {
        free(sys);
        return VLC_EGENERIC;
    }

    const uint32_t all = (1u << sys->channels) - 1;
    if (vlc_dsp_brickwall_Init(&sys->bw, sys->rate, sys->channels, all, all,
                               MAX_LOOKAHEAD_MS) != 0)
    {
        free(sys);
        return VLC_ENOMEM;
    }

    vlc_dsp_params_Bind(&sys->binding, aout, limiter_desc,
                        ARRAY_SIZE(limiter_desc), &sys->params);
    filter->p_sys = sys;

    sys->generation = vlc_dsp_params_Snapshot(&sys->binding, &sys->params,
                                              sizeof sys->params);
    ApplyParams(filter, sys);
    Flush(filter);

    filter->fmt_in.audio.i_format = VLC_CODEC_FL32;
    aout_FormatPrepare(&filter->fmt_in.audio);
    filter->fmt_out.audio = filter->fmt_in.audio;

    static const struct vlc_filter_operations ops =
    {
        .filter_audio = Process,
        .drain_audio = Drain,
        .flush = Flush,
        .close = Close,
    };
    filter->ops = &ops;
    return VLC_SUCCESS;
}

#define CEILING_TEXT N_("Ceiling")
#define CEILING_LONGTEXT N_("Output ceiling in dB. Peaks never exceed it.")
#define LOOKAHEAD_TEXT N_("Lookahead")
#define LOOKAHEAD_LONGTEXT N_("Lookahead in milliseconds. The gain is already " \
    "down when a peak arrives; longer is smoother. Changing it restarts the " \
    "limiter.")
#define RELEASE_TEXT N_("Release time")
#define RELEASE_LONGTEXT N_("Time in milliseconds for the gain to recover " \
    "90 % of a transient's reduction. Sustained reduction recovers more " \
    "slowly so dense material does not pump.")
#define HOLD_TEXT N_("Hold time")
#define HOLD_LONGTEXT N_("Time in milliseconds the reduction is held after " \
    "a peak before the release starts.")
#define INPUT_GAIN_TEXT N_("Input gain")
#define INPUT_GAIN_LONGTEXT N_("Gain in dB applied before limiting, to " \
    "maximise loudness.")
#define TRUEPEAK_TEXT N_("True peak")
#define TRUEPEAK_LONGTEXT N_("Detect inter-sample peaks (4x oversampled) so " \
    "the ceiling also holds after resampling or encoding.")

vlc_module_begin()
    set_shortname( N_("Limiter") )
    set_description( N_("Look-ahead brick-wall limiter") )
    set_capability( "audio filter", 0 )
    set_subcategory( SUBCAT_AUDIO_AFILTER )
    add_float_with_range( "limiter-ceiling", -0.3, -12.0, 0.0,
                          CEILING_TEXT, CEILING_LONGTEXT )
    add_float_with_range( "limiter-lookahead", 5.0, 1.0, MAX_LOOKAHEAD_MS,
                          LOOKAHEAD_TEXT, LOOKAHEAD_LONGTEXT )
    add_float_with_range( "limiter-release", 80.0, 5.0, 1000.0,
                          RELEASE_TEXT, RELEASE_LONGTEXT )
    add_float_with_range( "limiter-hold", 20.0, 0.0, 50.0,
                          HOLD_TEXT, HOLD_LONGTEXT )
    add_float_with_range( "limiter-input-gain", 0.0, 0.0, 24.0,
                          INPUT_GAIN_TEXT, INPUT_GAIN_LONGTEXT )
    add_bool( "limiter-truepeak", true, TRUEPEAK_TEXT, TRUEPEAK_LONGTEXT )
    set_callback( Open )
    add_shortcut( "limiter" )
vlc_module_end()
