/*****************************************************************************
 * loudness.c: BS.1770 K-weighting and momentary loudness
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

#include <string.h>
#include "loudness.h"

/* The WG4 interleaving order of vlc_aout.h (pi_vlc_chan_order_wg4). */
static const uint32_t wg4_order[VLC_DSP_MAX_CHANNELS] =
{
    VLC_DSP_CHAN_LEFT, VLC_DSP_CHAN_RIGHT,
    VLC_DSP_CHAN_MIDDLELEFT, VLC_DSP_CHAN_MIDDLERIGHT,
    VLC_DSP_CHAN_REARLEFT, VLC_DSP_CHAN_REARRIGHT, VLC_DSP_CHAN_REARCENTER,
    VLC_DSP_CHAN_CENTER, VLC_DSP_CHAN_LFE,
};

/* BS.1770-4: L, R, C weigh 1; the surrounds 1.41 (+1.5 dB); LFE is left
 * out. */
static float ChannelWeight(uint32_t chan)
{
    switch (chan)
    {
        case VLC_DSP_CHAN_LFE:
            return 0.0f;
        case VLC_DSP_CHAN_MIDDLELEFT:
        case VLC_DSP_CHAN_MIDDLERIGHT:
        case VLC_DSP_CHAN_REARLEFT:
        case VLC_DSP_CHAN_REARRIGHT:
        case VLC_DSP_CHAN_REARCENTER:
            return 1.41f;
        default:
            return 1.0f;
    }
}

int vlc_dsp_kweight_Init(vlc_dsp_kweight *kw, double fs, unsigned channels,
                         uint32_t physical_channels)
{
    if (channels == 0 || channels > VLC_DSP_MAX_CHANNELS)
        return -1;

    memset(kw, 0, sizeof (*kw));
    kw->channels = channels;

    /* Walk the WG4 order: the n-th set bit is the n-th interleaved
     * channel. If the mask does not describe `channels` channels, weight
     * them all equally. */
    unsigned idx = 0;
    for (unsigned i = 0; i < VLC_DSP_MAX_CHANNELS && idx < channels; i++)
        if (physical_channels & wg4_order[i])
            kw->weights[idx++] = ChannelWeight(wg4_order[i]);
    if (idx != channels)
        for (unsigned c = 0; c < channels; c++)
            kw->weights[c] = 1.0f;

    /* The two K-weighting stages, as RBJ designs that match the BS.1770
     * 48 kHz coefficients and scale to any rate. */
    vlc_dsp_kweight_Design(kw, fs, 1681.974450955533, 0.7071752369554196,
                           3.999843853973347, 38.13547087602444,
                           0.5003270373238773);
    return 0;
}

void vlc_dsp_kweight_Design(vlc_dsp_kweight *kw, double fs,
                            double shelf_hz, double shelf_q, double shelf_db,
                            double highpass_hz, double highpass_q)
{
    vlc_dsp_biquad_HighShelf(&kw->shelf, shelf_hz, shelf_q, shelf_db, fs);
    vlc_dsp_biquad_Highpass(&kw->highpass, highpass_hz, highpass_q, fs);
}

void vlc_dsp_kweight_Reset(vlc_dsp_kweight *kw)
{
    memset(kw->st_shelf, 0, sizeof (kw->st_shelf));
    memset(kw->st_highpass, 0, sizeof (kw->st_highpass));
}

void vlc_dsp_kweight_Power(vlc_dsp_kweight *kw, const float *in,
                           unsigned frames, float *power)
{
    const unsigned channels = kw->channels;

    for (unsigned i = 0; i < frames; i++)
        power[i] = 0.0f;

    for (unsigned c = 0; c < channels; c++)
    {
        const float weight = kw->weights[c];
        if (weight == 0.0f)
            continue;

        vlc_dsp_biquad_state *s1 = &kw->st_shelf[c];
        vlc_dsp_biquad_state *s2 = &kw->st_highpass[c];
        const float *src = in + c;

        for (unsigned i = 0; i < frames; i++)
        {
            double v = src[i * channels];
            /* A NaN or infinity would poison the filter state for good. */
            if (!(v - v == 0.0))
                v = 0.0;
            v = vlc_dsp_biquad_Tick(&kw->shelf, s1, v);
            v = vlc_dsp_biquad_Tick(&kw->highpass, s2, v);
            power[i] += (float)(weight * v * v);
        }
        vlc_dsp_biquad_Flush(s1);
        vlc_dsp_biquad_Flush(s2);
    }
}

void vlc_dsp_loudness_Init(vlc_dsp_loudness *l, double fs)
{
    memset(l, 0, sizeof (*l));
    l->block_len = (unsigned)(0.1 * fs + 0.5);
    if (l->block_len < 1)
        l->block_len = 1;
    vlc_dsp_loudness_Reset(l);
}

void vlc_dsp_loudness_Reset(vlc_dsp_loudness *l)
{
    l->block_pos = 0;
    l->block_count = 0;
    l->block_idx = 0;
    l->acc = 0.0;
    memset(l->blocks, 0, sizeof (l->blocks));
    l->lufs = -INFINITY;
}
