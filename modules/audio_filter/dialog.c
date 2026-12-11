/*****************************************************************************
 * dialog.c: speech clarity for the center channel of surround sources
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

/*
 * Film and TV mixes carry the dialogue in the center channel. When such a mix
 * is folded down to stereo the center is spread over left and right at -3 dB
 * and competes with the effects and music in those channels, which is why
 * speech gets hard to follow on a stereo system or headphones.
 *
 * This filter runs on the original surround layout, before the downmix in the
 * output pipeline: it boosts the center channel, tidies it with a high-pass
 * and a presence peak, and holds it under a brick-wall limiter so the boost
 * makes it dense rather than clipped. The other channels can be ducked by a
 * fixed amount. A source without a center channel is left alone.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_aout.h>
#include <vlc_filter.h>
#include <vlc_block.h>

#include "dsp/biquad.h"
#include "dsp/brickwall.h"
#include "dsp/envelope.h"
#include "dsp/params.h"
#include "dsp/latency.h"

#define MAX_LOOKAHEAD_MS 20.0
#define HOLD_MS 20.0
#define PRESENCE_HZ 3000.0
#define PRESENCE_Q 1.0

struct dialog_params
{
    float boost;
    float ceiling;
    float highpass;
    float presence;
    float duck;
    float release;
    float lookahead;
    bool  truepeak;
};

typedef struct
{
    vlc_dsp_params binding;
    struct dialog_params params;
    unsigned generation;

    unsigned channels;
    unsigned rate;
    int center;     /* interleaved index of the center channel */
    int lfe;        /* interleaved index of the LFE, or -1 */

    bool highpass_on;
    vlc_dsp_biquad_coeffs highpass, presence;
    vlc_dsp_biquad_state st_highpass, st_presence;
    float duck_gain;

    vlc_dsp_brickwall bw;
    vlc_dsp_latency latency;
} filter_sys_t;

#define P(field) offsetof(struct dialog_params, field)
static const vlc_dsp_param_desc dialog_desc[] =
{
    { "dialog-boost",     VLC_DSP_PARAM_FLOAT, P(boost),       0.f,  18.f },
    { "dialog-ceiling",   VLC_DSP_PARAM_FLOAT, P(ceiling),   -12.f,   0.f },
    { "dialog-highpass",  VLC_DSP_PARAM_FLOAT, P(highpass),    0.f, 200.f },
    { "dialog-presence",  VLC_DSP_PARAM_FLOAT, P(presence),    0.f,   6.f },
    { "dialog-duck",      VLC_DSP_PARAM_FLOAT, P(duck),        0.f,  12.f },
    { "dialog-release",   VLC_DSP_PARAM_FLOAT, P(release),     5.f, 1000.f },
    { "dialog-lookahead", VLC_DSP_PARAM_FLOAT, P(lookahead),   1.f, MAX_LOOKAHEAD_MS },
    { "dialog-truepeak",  VLC_DSP_PARAM_BOOL,  P(truepeak),    0.f,   1.f },
};
#undef P

static void Flush(filter_t *filter);

static void ApplyParams(filter_t *filter, filter_sys_t *sys)
{
    const struct dialog_params *p = &sys->params;

    sys->highpass_on = p->highpass >= 10.0f;
    if (sys->highpass_on)
        vlc_dsp_biquad_Highpass(&sys->highpass, p->highpass,
                                VLC_DSP_BUTTERWORTH_Q, sys->rate);
    vlc_dsp_biquad_Peak(&sys->presence, PRESENCE_HZ, PRESENCE_Q, p->presence,
                        sys->rate);
    sys->duck_gain = (float)vlc_dsp_Db2Lin(-p->duck);

    const vlc_dsp_brickwall_params bp =
    {
        .ceiling_db    = p->ceiling,
        .lookahead_ms  = p->lookahead,
        .release_ms    = p->release,
        .hold_ms       = HOLD_MS,
        .input_gain_db = p->boost,
        .truepeak      = p->truepeak,
    };
    if (vlc_dsp_brickwall_SetParams(&sys->bw, &bp))
    {
        vlc_dsp_latency_Reset(&sys->latency, vlc_dsp_brickwall_Latency(&sys->bw));
        msg_Dbg(filter, "dialog latency: %u samples (%.1f ms)",
                vlc_dsp_brickwall_Latency(&sys->bw),
                1000.0 * vlc_dsp_brickwall_Latency(&sys->bw) / sys->rate);
    }
}

static void Run(filter_sys_t *sys, float *buf, unsigned frames)
{
    const unsigned channels = sys->channels;
    const int center = sys->center, lfe = sys->lfe;
    const float duck = sys->duck_gain;

    for (unsigned i = 0; i < frames; i++)
    {
        float *frame = buf + (size_t)i * channels;
        double c = frame[center];
        if (!(c == c))
            c = 0.0;
        if (sys->highpass_on)
            c = vlc_dsp_biquad_Tick(&sys->highpass, &sys->st_highpass, c);
        c = vlc_dsp_biquad_Tick(&sys->presence, &sys->st_presence, c);
        frame[center] = (float)c;

        if (duck != 1.0f)
            for (unsigned k = 0; k < channels; k++)
                if ((int)k != center && (int)k != lfe)
                    frame[k] *= duck;
    }
    vlc_dsp_biquad_Flush(&sys->st_highpass);
    vlc_dsp_biquad_Flush(&sys->st_presence);

    /* Boost and limit the center; every channel is delayed alike. */
    vlc_dsp_brickwall_Process(&sys->bw, buf, frames);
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

    Run(sys, (float *)block->p_buffer, block->i_nb_samples);
    return vlc_dsp_latency_Trim(&sys->latency, block, sys->channels, sys->rate);
}

static block_t *Drain(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    const unsigned delay = vlc_dsp_brickwall_Latency(&sys->bw);

    block_t *tail = vlc_dsp_latency_Tail(&sys->latency, delay, sys->channels,
                                         sys->rate);
    if (tail == NULL)
        return NULL;
    Run(sys, (float *)tail->p_buffer, delay);
    tail = vlc_dsp_latency_Trim(&sys->latency, tail, sys->channels, sys->rate);
    Flush(filter);
    return tail;
}

static void Flush(filter_t *filter)
{
    filter_sys_t *sys = filter->p_sys;
    memset(&sys->st_highpass, 0, sizeof sys->st_highpass);
    memset(&sys->st_presence, 0, sizeof sys->st_presence);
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
    const audio_sample_format_t *fmt = &filter->fmt_in.audio;

    /* Decide before touching the formats: a refused filter must leave them
     * as they were. */
    const unsigned channels = aout_FormatNbChannels(fmt);
    if (!(fmt->i_physical_channels & AOUT_CHAN_CENTER) || channels <= 2
     || channels > AOUT_CHAN_MAX || fmt->i_rate == 0)
    {
        msg_Dbg(filter, "dialog: needs a surround source with a center "
                "channel, skipping");
        return VLC_EGENERIC;
    }

    /* The n-th channel present in WG4 order is interleaved channel n. */
    int center = -1, lfe = -1, idx = 0;
    for (unsigned i = 0; pi_vlc_chan_order_wg4[i] != 0; i++)
    {
        if (!(fmt->i_physical_channels & pi_vlc_chan_order_wg4[i]))
            continue;
        if (pi_vlc_chan_order_wg4[i] == AOUT_CHAN_CENTER)
            center = idx;
        else if (pi_vlc_chan_order_wg4[i] == AOUT_CHAN_LFE)
            lfe = idx;
        idx++;
    }
    if (center < 0 || (unsigned)idx != channels)
        return VLC_EGENERIC;

    filter_sys_t *sys = calloc(1, sizeof (*sys));
    if (unlikely(sys == NULL))
        return VLC_ENOMEM;
    sys->channels = channels;
    sys->rate = fmt->i_rate;
    sys->center = center;
    sys->lfe = lfe;

    const uint32_t center_mask = 1u << center;
    if (vlc_dsp_brickwall_Init(&sys->bw, sys->rate, channels, center_mask,
                               center_mask, MAX_LOOKAHEAD_MS) != 0)
    {
        free(sys);
        return VLC_ENOMEM;
    }

    vlc_dsp_params_Bind(&sys->binding, aout, dialog_desc,
                        ARRAY_SIZE(dialog_desc), &sys->params);
    filter->p_sys = sys;

    sys->generation = vlc_dsp_params_Snapshot(&sys->binding, &sys->params,
                                              sizeof sys->params);
    ApplyParams(filter, sys);
    Flush(filter);
    msg_Dbg(filter, "dialog: center channel %d of %u%s", center, channels,
            lfe >= 0 ? ", LFE left alone" : "");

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

#define BOOST_TEXT N_("Dialogue boost")
#define BOOST_LONGTEXT N_("Gain in dB applied to the center channel before " \
    "its limiter.")
#define CEILING_TEXT N_("Ceiling")
#define CEILING_LONGTEXT N_("Peak level in dB the center channel is held " \
    "under.")
#define HIGHPASS_TEXT N_("High-pass")
#define HIGHPASS_LONGTEXT N_("Cut-off in Hz of a high-pass on the center " \
    "channel, to remove rumble under the voice. 0 disables it.")
#define PRESENCE_TEXT N_("Presence")
#define PRESENCE_LONGTEXT N_("Boost in dB around 3 kHz on the center " \
    "channel, where consonants live.")
#define DUCK_TEXT N_("Duck others")
#define DUCK_LONGTEXT N_("Attenuation in dB of every channel but the center " \
    "and the LFE.")
#define RELEASE_TEXT N_("Release time")
#define RELEASE_LONGTEXT N_("Release time of the center limiter in " \
    "milliseconds.")
#define LOOKAHEAD_TEXT N_("Lookahead")
#define LOOKAHEAD_LONGTEXT N_("Lookahead of the center limiter in " \
    "milliseconds. Changing it restarts the filter.")
#define TRUEPEAK_TEXT N_("True peak")
#define TRUEPEAK_LONGTEXT N_("Detect inter-sample peaks on the center " \
    "channel.")

vlc_module_begin()
    set_shortname( N_("Dialogue") )
    set_description( N_("Speech clarity for surround center channel") )
    set_capability( "audio filter", 0 )
    set_subcategory( SUBCAT_AUDIO_AFILTER )
    add_float_with_range( "dialog-boost", 6.0, 0.0, 18.0,
                          BOOST_TEXT, BOOST_LONGTEXT )
    add_float_with_range( "dialog-ceiling", -1.0, -12.0, 0.0,
                          CEILING_TEXT, CEILING_LONGTEXT )
    add_float_with_range( "dialog-highpass", 100.0, 0.0, 200.0,
                          HIGHPASS_TEXT, HIGHPASS_LONGTEXT )
    add_float_with_range( "dialog-presence", 3.0, 0.0, 6.0,
                          PRESENCE_TEXT, PRESENCE_LONGTEXT )
    add_float_with_range( "dialog-duck", 0.0, 0.0, 12.0,
                          DUCK_TEXT, DUCK_LONGTEXT )
    add_float_with_range( "dialog-release", 120.0, 5.0, 1000.0,
                          RELEASE_TEXT, RELEASE_LONGTEXT )
    add_float_with_range( "dialog-lookahead", 5.0, 1.0, MAX_LOOKAHEAD_MS,
                          LOOKAHEAD_TEXT, LOOKAHEAD_LONGTEXT )
    add_bool( "dialog-truepeak", false, TRUEPEAK_TEXT, TRUEPEAK_LONGTEXT )
    set_callback( Open )
    add_shortcut( "dialog" )
vlc_module_end()
