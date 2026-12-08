/*****************************************************************************
 * mbcomp.c: three-band multiband compressor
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

#include "dsp/loudness.h"
#include "dsp/autolevel.h"
#include "dsp/crossover.h"
#include "dsp/rider.h"
#include "dsp/params.h"

struct mbcomp_params
{
    float xover_low;
    float xover_high;
    float ratio;
    float max_gain;
    float attack;
    float release;
    float gate;
    float threshold[VLC_DSP_RIDER_BANDS];
    float gain[VLC_DSP_RIDER_BANDS];
};

typedef struct
{
    vlc_dsp_params binding;
    struct mbcomp_params params;

    vlc_dsp_kweight kweight;
    vlc_dsp_autolevel level;    /* only its gates are used */
    vlc_dsp_xover3 xover;
    vlc_dsp_rider rider;
    unsigned channels;

    float *power, *release_scale;
    float *low, *mid, *high;
    unsigned capacity;
} filter_sys_t;

#define P(field) offsetof(struct mbcomp_params, field)
static const vlc_dsp_param_desc mbcomp_desc[] =
{
    { "mbcomp-xover-low",      VLC_DSP_PARAM_FLOAT, P(xover_low),    VLC_DSP_XOVER_MIN_HZ, VLC_DSP_XOVER_MAX_HZ },
    { "mbcomp-xover-high",     VLC_DSP_PARAM_FLOAT, P(xover_high),   VLC_DSP_XOVER_MIN_HZ, VLC_DSP_XOVER_MAX_HZ },
    { "mbcomp-ratio",          VLC_DSP_PARAM_FLOAT, P(ratio),          1.f,  20.f },
    { "mbcomp-max-gain",       VLC_DSP_PARAM_FLOAT, P(max_gain),       0.f,  24.f },
    { "mbcomp-attack",         VLC_DSP_PARAM_FLOAT, P(attack),      0.25f,   4.f },
    { "mbcomp-release",        VLC_DSP_PARAM_FLOAT, P(release),     0.25f,   4.f },
    { "mbcomp-gate",           VLC_DSP_PARAM_FLOAT, P(gate),         -60.f,   0.f },
    { "mbcomp-low-threshold",  VLC_DSP_PARAM_FLOAT, P(threshold[0]), -60.f,   0.f },
    { "mbcomp-mid-threshold",  VLC_DSP_PARAM_FLOAT, P(threshold[1]), -60.f,   0.f },
    { "mbcomp-high-threshold", VLC_DSP_PARAM_FLOAT, P(threshold[2]), -60.f,   0.f },
    { "mbcomp-low-gain",       VLC_DSP_PARAM_FLOAT, P(gain[0]),      -12.f,  12.f },
    { "mbcomp-mid-gain",       VLC_DSP_PARAM_FLOAT, P(gain[1]),      -12.f,  12.f },
    { "mbcomp-high-gain",      VLC_DSP_PARAM_FLOAT, P(gain[2]),      -12.f,  12.f },
};
#undef P

static int Reserve(filter_sys_t *sys, unsigned frames)
{
    if (frames <= sys->capacity)
        return VLC_SUCCESS;

    float **bufs[] = { &sys->power, &sys->release_scale,
                       &sys->low, &sys->mid, &sys->high };
    const size_t sizes[] = { frames, frames,
                             (size_t)frames * sys->channels,
                             (size_t)frames * sys->channels,
                             (size_t)frames * sys->channels };
    for (size_t i = 0; i < ARRAY_SIZE(bufs); i++)
    {
        float *p = realloc(*bufs[i], sizes[i] * sizeof (float));
        if (p == NULL)
            return VLC_ENOMEM;
        *bufs[i] = p;
    }
    sys->capacity = frames;
    return VLC_SUCCESS;
}

static block_t *Process(filter_t *filter, block_t *block)
{
    filter_sys_t *sys = filter->p_sys;
    const unsigned frames = block->i_nb_samples;
    float *buf = (float *)block->p_buffer;

    if (Reserve(sys, frames) != VLC_SUCCESS)
        return block;

    vlc_dsp_params_Snapshot(&sys->binding, &sys->params, sizeof sys->params);
    const struct mbcomp_params *mp = &sys->params;

    vlc_dsp_xover3_SetCrossovers(&sys->xover, mp->xover_low, mp->xover_high);

    vlc_dsp_rider_params rp =
    {
        .density       = 1.0 - 1.0 / mp->ratio,
        .max_gain_db   = mp->max_gain,
        .attack_scale  = mp->attack,
        .release_scale = mp->release,
    };
    for (unsigned b = 0; b < VLC_DSP_RIDER_BANDS; b++)
    {
        rp.threshold_db[b] = mp->threshold[b];
        rp.gain_db[b] = mp->gain[b];
    }
    vlc_dsp_rider_SetParams(&sys->rider, &rp);

    /* The level controller runs with its gain disabled: only the pause gate
     * is wanted, so the riders do not lift a pause or the noise floor. */
    const vlc_dsp_autolevel_params lp =
    {
        .enabled = false, .target_lufs = -18.0, .max_boost_db = 0.0,
        .max_cut_db = 0.0, .speed = 1.0, .gate_db = mp->gate,
    };
    vlc_dsp_kweight_Power(&sys->kweight, buf, frames, sys->power);
    vlc_dsp_autolevel_Run(&sys->level, &lp, sys->power, frames, NULL,
                          sys->release_scale);

    vlc_dsp_xover3_Split(&sys->xover, buf, frames, sys->low, sys->mid, sys->high);
    vlc_dsp_rider_Process(&sys->rider, sys->low, sys->mid, sys->high, frames,
                          NULL, sys->release_scale, buf);
    return block;
}

static void Flush(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    vlc_dsp_kweight_Reset(&sys->kweight);
    vlc_dsp_autolevel_Reset(&sys->level);
    vlc_dsp_xover3_Reset(&sys->xover);
    vlc_dsp_rider_Reset(&sys->rider);
}

static void Close(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    vlc_dsp_params_Unbind(&sys->binding);
    vlc_dsp_xover3_Destroy(&sys->xover);
    free(sys->power);
    free(sys->release_scale);
    free(sys->low);
    free(sys->mid);
    free(sys->high);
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
                             fmt->i_physical_channels) != 0
     || vlc_dsp_xover3_Init(&sys->xover, fmt->i_rate, channels, 150.0, 2500.0) != 0)
    {
        vlc_dsp_xover3_Destroy(&sys->xover);
        free(sys);
        return VLC_EGENERIC;
    }
    vlc_dsp_autolevel_Init(&sys->level, fmt->i_rate);
    vlc_dsp_rider_Init(&sys->rider, fmt->i_rate, channels);

    vlc_dsp_params_Bind(&sys->binding, aout, mbcomp_desc,
                        ARRAY_SIZE(mbcomp_desc), &sys->params);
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

#define XOVER_LOW_TEXT N_("Low crossover")
#define XOVER_LOW_LONGTEXT N_("Frequency in Hz between the low and mid bands.")
#define XOVER_HIGH_TEXT N_("High crossover")
#define XOVER_HIGH_LONGTEXT N_("Frequency in Hz between the mid and high bands.")
#define RATIO_TEXT N_("Ratio")
#define RATIO_LONGTEXT N_("Compression ratio (n:1) above each band's " \
    "threshold. 1 is unity; higher ratios also lift quiet bands by a " \
    "matching share of the maximum gain.")
#define MAX_GAIN_TEXT N_("Maximum gain")
#define MAX_GAIN_LONGTEXT N_("Most lift in dB a band quieter than its " \
    "threshold may receive.")
#define ATTACK_TEXT N_("Attack")
#define ATTACK_LONGTEXT N_("Multiplier of the band attack times " \
    "(30, 12 and 5 ms).")
#define RELEASE_TEXT N_("Release")
#define RELEASE_LONGTEXT N_("Multiplier of the band release times " \
    "(10, 20 and 30 dB/s at 1).")
#define GATE_TEXT N_("Pause gate")
#define GATE_LONGTEXT N_("How far below the programme level, in LU, the " \
    "bands stop releasing, so pauses and background noise are not lifted.")
#define LOW_THRESHOLD_TEXT N_("Low threshold")
#define MID_THRESHOLD_TEXT N_("Mid threshold")
#define HIGH_THRESHOLD_TEXT N_("High threshold")
#define THRESHOLD_LONGTEXT N_("Level in dBFS the band is ridden towards.")
#define LOW_GAIN_TEXT N_("Low gain")
#define MID_GAIN_TEXT N_("Mid gain")
#define HIGH_GAIN_TEXT N_("High gain")
#define GAIN_LONGTEXT N_("Static output gain of the band in dB.")

vlc_module_begin()
    set_shortname( N_("Multiband") )
    set_description( N_("Three-band multiband compressor") )
    set_capability( "audio filter", 0 )
    set_subcategory( SUBCAT_AUDIO_AFILTER )
    add_float_with_range( "mbcomp-xover-low", 150.0,
                          VLC_DSP_XOVER_MIN_HZ, VLC_DSP_XOVER_MAX_HZ,
                          XOVER_LOW_TEXT, XOVER_LOW_LONGTEXT )
    add_float_with_range( "mbcomp-xover-high", 2500.0,
                          VLC_DSP_XOVER_MIN_HZ, VLC_DSP_XOVER_MAX_HZ,
                          XOVER_HIGH_TEXT, XOVER_HIGH_LONGTEXT )
    add_float_with_range( "mbcomp-ratio", 2.0, 1.0, 20.0,
                          RATIO_TEXT, RATIO_LONGTEXT )
    add_float_with_range( "mbcomp-max-gain", 12.0, 0.0, 24.0,
                          MAX_GAIN_TEXT, MAX_GAIN_LONGTEXT )
    add_float_with_range( "mbcomp-attack", 1.0, 0.25, 4.0,
                          ATTACK_TEXT, ATTACK_LONGTEXT )
    add_float_with_range( "mbcomp-release", 1.0, 0.25, 4.0,
                          RELEASE_TEXT, RELEASE_LONGTEXT )
    add_float_with_range( "mbcomp-gate", -20.0, -60.0, 0.0,
                          GATE_TEXT, GATE_LONGTEXT )
    add_float_with_range( "mbcomp-low-threshold", -15.5, -60.0, 0.0,
                          LOW_THRESHOLD_TEXT, THRESHOLD_LONGTEXT )
    add_float_with_range( "mbcomp-mid-threshold", -20.5, -60.0, 0.0,
                          MID_THRESHOLD_TEXT, THRESHOLD_LONGTEXT )
    add_float_with_range( "mbcomp-high-threshold", -23.0, -60.0, 0.0,
                          HIGH_THRESHOLD_TEXT, THRESHOLD_LONGTEXT )
    add_float_with_range( "mbcomp-low-gain", 0.0, -12.0, 12.0,
                          LOW_GAIN_TEXT, GAIN_LONGTEXT )
    add_float_with_range( "mbcomp-mid-gain", 0.0, -12.0, 12.0,
                          MID_GAIN_TEXT, GAIN_LONGTEXT )
    add_float_with_range( "mbcomp-high-gain", 0.0, -12.0, 12.0,
                          HIGH_GAIN_TEXT, GAIN_LONGTEXT )
    set_callback( Open )
    add_shortcut( "mbcomp" )
vlc_module_end()
