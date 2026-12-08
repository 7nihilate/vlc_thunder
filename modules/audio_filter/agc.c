/*****************************************************************************
 * agc.c: loudness-based automatic gain control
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

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_aout.h>
#include <vlc_filter.h>
#include <vlc_block.h>

#include "dsp/envelope.h"
#include "dsp/loudness.h"
#include "dsp/autolevel.h"
#include "dsp/params.h"

#include <assert.h>

/* The DSP library carries its own copy of the channel masks. */
static_assert(VLC_DSP_CHAN_CENTER      == AOUT_CHAN_CENTER &&
              VLC_DSP_CHAN_LEFT        == AOUT_CHAN_LEFT &&
              VLC_DSP_CHAN_RIGHT       == AOUT_CHAN_RIGHT &&
              VLC_DSP_CHAN_REARCENTER  == AOUT_CHAN_REARCENTER &&
              VLC_DSP_CHAN_REARLEFT    == AOUT_CHAN_REARLEFT &&
              VLC_DSP_CHAN_REARRIGHT   == AOUT_CHAN_REARRIGHT &&
              VLC_DSP_CHAN_MIDDLELEFT  == AOUT_CHAN_MIDDLELEFT &&
              VLC_DSP_CHAN_MIDDLERIGHT == AOUT_CHAN_MIDDLERIGHT &&
              VLC_DSP_CHAN_LFE         == AOUT_CHAN_LFE &&
              VLC_DSP_MAX_CHANNELS     == AOUT_CHAN_MAX,
              "dsp/loudness.h channel masks are out of step with vlc_es.h");

struct agc_params
{
    float target;
    float max_boost;
    float max_cut;
    float speed;
    float gate;
};

typedef struct
{
    vlc_dsp_params binding;
    struct agc_params params;

    vlc_dsp_kweight kweight;
    vlc_dsp_autolevel level;
    unsigned channels;

    float *power, *gain;
    unsigned capacity;
} filter_sys_t;

static const vlc_dsp_param_desc agc_desc[] =
{
    { "agc-target",    VLC_DSP_PARAM_FLOAT, offsetof(struct agc_params, target),    -40.f,  0.f },
    { "agc-max-boost", VLC_DSP_PARAM_FLOAT, offsetof(struct agc_params, max_boost),   0.f, 30.f },
    { "agc-max-cut",   VLC_DSP_PARAM_FLOAT, offsetof(struct agc_params, max_cut),     0.f, 40.f },
    { "agc-speed",     VLC_DSP_PARAM_FLOAT, offsetof(struct agc_params, speed),    0.25f,  4.f },
    { "agc-gate",      VLC_DSP_PARAM_FLOAT, offsetof(struct agc_params, gate),      -60.f,  0.f },
};

static int Reserve(filter_sys_t *sys, unsigned frames)
{
    if (frames <= sys->capacity)
        return VLC_SUCCESS;
    float *power = realloc(sys->power, frames * sizeof (float));
    if (power == NULL)
        return VLC_ENOMEM;
    sys->power = power;
    float *gain = realloc(sys->gain, frames * sizeof (float));
    if (gain == NULL)
        return VLC_ENOMEM;
    sys->gain = gain;
    sys->capacity = frames;
    return VLC_SUCCESS;
}

static block_t *Process(filter_t *filter, block_t *block)
{
    filter_sys_t *sys = filter->p_sys;
    const unsigned frames = block->i_nb_samples;
    const unsigned channels = sys->channels;
    float *buf = (float *)block->p_buffer;

    if (Reserve(sys, frames) != VLC_SUCCESS)
        return block; /* pass through untouched */

    vlc_dsp_params_Snapshot(&sys->binding, &sys->params, sizeof sys->params);
    const vlc_dsp_autolevel_params p =
    {
        .enabled      = true,
        .target_lufs  = sys->params.target,
        .max_boost_db = sys->params.max_boost,
        .max_cut_db   = sys->params.max_cut,
        .speed        = sys->params.speed,
        .gate_db      = sys->params.gate,
    };

    /* The detector reads the K-weighted signal; the audio itself is only
     * scaled. */
    vlc_dsp_kweight_Power(&sys->kweight, buf, frames, sys->power);
    vlc_dsp_autolevel_Run(&sys->level, &p, sys->power, frames, sys->gain, NULL);

    for (unsigned i = 0; i < frames; i++)
    {
        const float g = sys->gain[i];
        float *frame = buf + (size_t)i * channels;
        for (unsigned c = 0; c < channels; c++)
            frame[c] *= g;
    }
    return block;
}

static void Flush(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    /* Forget the programme, but keep the gain: a seek within the same
     * material should not pump. */
    const double gain_db = sys->level.gain_db;
    vlc_dsp_kweight_Reset(&sys->kweight);
    vlc_dsp_autolevel_Reset(&sys->level);
    sys->level.gain_db = gain_db;
    sys->level.gain_from = sys->level.gain_to = vlc_dsp_Db2Lin(gain_db);
}

static void Close(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    vlc_dsp_params_Unbind(&sys->binding);
    free(sys->power);
    free(sys->gain);
    free(sys);
}

static int Open(vlc_object_t *obj)
{
    filter_t *filter = (filter_t *)obj;
    vlc_object_t *aout = vlc_object_parent(filter);
    const audio_sample_format_t *fmt = &filter->fmt_in.audio;

    const unsigned channels = aout_FormatNbChannels(fmt);
    if (channels == 0 || channels > VLC_DSP_MAX_CHANNELS || fmt->i_rate == 0)
        return VLC_EGENERIC;

    filter_sys_t *sys = calloc(1, sizeof (*sys));
    if (unlikely(sys == NULL))
        return VLC_ENOMEM;
    sys->channels = channels;

    if (vlc_dsp_kweight_Init(&sys->kweight, fmt->i_rate, channels,
                             fmt->i_physical_channels) != 0)
    {
        free(sys);
        return VLC_EGENERIC;
    }
    vlc_dsp_autolevel_Init(&sys->level, fmt->i_rate);

    vlc_dsp_params_Bind(&sys->binding, aout, agc_desc, ARRAY_SIZE(agc_desc),
                        &sys->params);
    filter->p_sys = sys;

    filter->fmt_in.audio.i_format = VLC_CODEC_FL32;
    aout_FormatPrepare(&filter->fmt_in.audio);
    filter->fmt_out.audio = filter->fmt_in.audio;

    static const struct vlc_filter_operations ops =
    {
        .filter_audio = Process,
        .flush = Flush,
        .close = Close,
    };
    filter->ops = &ops;
    return VLC_SUCCESS;
}

#define TARGET_TEXT N_("Target loudness")
#define TARGET_LONGTEXT N_("Loudness the programme is levelled towards, " \
    "in LUFS (BS.1770 momentary).")
#define MAX_BOOST_TEXT N_("Maximum boost")
#define MAX_BOOST_LONGTEXT N_("Most gain in dB the control may add.")
#define MAX_CUT_TEXT N_("Maximum cut")
#define MAX_CUT_LONGTEXT N_("Most gain in dB the control may take away.")
#define SPEED_TEXT N_("Speed")
#define SPEED_LONGTEXT N_("Rate multiplier. 1 falls with a 1 s and rises " \
    "with an 8 s time constant (never faster than 3 dB/s); 4 is four times " \
    "faster, 0.25 four times slower.")
#define GATE_TEXT N_("Pause gate")
#define GATE_LONGTEXT N_("How far below the programme level, in LU, the " \
    "gain stops rising, so pauses and background noise are not turned up.")

vlc_module_begin()
    set_shortname( N_("Auto gain") )
    set_description( N_("Loudness-based automatic gain control") )
    set_capability( "audio filter", 0 )
    set_subcategory( SUBCAT_AUDIO_AFILTER )
    add_float_with_range( "agc-target", -18.0, -40.0, 0.0,
                          TARGET_TEXT, TARGET_LONGTEXT )
    add_float_with_range( "agc-max-boost", 15.0, 0.0, 30.0,
                          MAX_BOOST_TEXT, MAX_BOOST_LONGTEXT )
    add_float_with_range( "agc-max-cut", 20.0, 0.0, 40.0,
                          MAX_CUT_TEXT, MAX_CUT_LONGTEXT )
    add_float_with_range( "agc-speed", 1.0, 0.25, 4.0,
                          SPEED_TEXT, SPEED_LONGTEXT )
    add_float_with_range( "agc-gate", -20.0, -60.0, 0.0,
                          GATE_TEXT, GATE_LONGTEXT )
    set_callback( Open )
    add_shortcut( "agc" )
vlc_module_end()
