/*****************************************************************************
 * dsp_chain.c: dialog / agc / mbcomp / limiter audio filter chain tests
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

#include <vlc_common.h>
#include <vlc_aout.h>
#include <vlc_block.h>
#include <vlc_tick.h>

#include "../../libvlc/test.h"
#include "../lib/libvlc_internal.h"

/* Measurement helpers from the DSP library the modules are built on. */
#include "../modules/audio_filter/dsp/loudness.h"
#include "../modules/audio_filter/dsp/brickwall.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_FRAMES 1024

/*****************************************************************************
 * Running a filter chain
 *****************************************************************************/

typedef struct
{
    float *data;
    size_t frames;
    unsigned channels;
} capture_t;

static void Capture(capture_t *cap, block_t *chain)
{
    while (chain != NULL)
    {
        block_t *next = chain->p_next;
        const size_t n = chain->i_nb_samples;
        const size_t floats = n * cap->channels;

        float *data = realloc(cap->data,
                              (cap->frames * cap->channels + floats)
                              * sizeof (float));
        assert(data != NULL);
        cap->data = data;
        assert(chain->i_buffer >= floats * sizeof (float));
        memcpy(cap->data + cap->frames * cap->channels, chain->p_buffer,
               floats * sizeof (float));
        cap->frames += n;

        block_Release(chain);
        chain = next;
    }
}

static void SetFloat(vlc_object_t *obj, const char *name, float value)
{
    var_Create(obj, name, VLC_VAR_FLOAT);
    var_SetFloat(obj, name, value);
}

static void SetBool(vlc_object_t *obj, const char *name, bool value)
{
    var_Create(obj, name, VLC_VAR_BOOL);
    var_SetBool(obj, name, value);
}

static void SetString(vlc_object_t *obj, const char *name, const char *value)
{
    var_Create(obj, name, VLC_VAR_STRING);
    var_SetString(obj, name, value);
}

static audio_sample_format_t Format(unsigned rate, uint32_t channels)
{
    audio_sample_format_t fmt =
    {
        .i_format = VLC_CODEC_FL32,
        .i_rate = rate,
        .i_physical_channels = channels,
        .channel_type = AUDIO_CHANNEL_TYPE_BITMAP,
    };
    aout_FormatPrepare(&fmt);
    return fmt;
}

/**
 * Builds the user filter chain `chain` between the two formats, pushes
 * `frames` interleaved FL32 frames through it in BLOCK_FRAMES blocks, drains
 * it and gathers the output.
 */
static bool RunChain(vlc_object_t *obj, const char *chain,
                     const audio_sample_format_t *in,
                     const audio_sample_format_t *out,
                     const float *input, size_t frames, capture_t *cap)
{
    SetString(obj, "audio-filter", chain);

    aout_filters_t *filters = aout_FiltersNew(obj, in, out, NULL);
    if (filters == NULL)
    {
        test_log("cannot build the pipeline '%s'\n", chain);
        return false;
    }

    const unsigned in_channels = aout_FormatNbChannels(in);
    cap->data = NULL;
    cap->frames = 0;
    cap->channels = aout_FormatNbChannels(out);

    vlc_tick_t pts = VLC_TICK_0;
    for (size_t pos = 0; pos < frames; pos += BLOCK_FRAMES)
    {
        const size_t n = frames - pos < BLOCK_FRAMES ? frames - pos
                                                     : BLOCK_FRAMES;
        block_t *block = block_Alloc(n * in_channels * sizeof (float));
        assert(block != NULL);
        memcpy(block->p_buffer, input + pos * in_channels,
               n * in_channels * sizeof (float));
        block->i_nb_samples = n;
        block->i_pts = pts;
        block->i_length = vlc_tick_from_samples(n, in->i_rate);
        pts += block->i_length;

        Capture(cap, aout_FiltersPlay(filters, block, 1.f));
    }
    Capture(cap, aout_FiltersDrain(filters));

    aout_FiltersDelete(obj, filters);
    return true;
}

/*****************************************************************************
 * Measurements
 *****************************************************************************/

static double Rms(const float *buf, size_t frames, unsigned channels,
                  unsigned channel, size_t from)
{
    double acc = 0.0;
    for (size_t i = from; i < frames; i++)
        acc += (double)buf[i * channels + channel] * buf[i * channels + channel];
    return frames > from ? sqrt(acc / (frames - from)) : 0.0;
}

static double Peak(const float *buf, size_t frames, unsigned channels,
                   unsigned channel)
{
    double peak = 0.0;
    for (size_t i = 0; i < frames; i++)
    {
        const double v = fabs((double)buf[i * channels + channel]);
        if (v > peak)
            peak = v;
    }
    return peak;
}

/* Goertzel magnitude (sine amplitude) of one tone over `n` frames. */
static double Tone(const float *buf, size_t n, unsigned channels,
                   unsigned channel, double freq, double fs)
{
    const double w = 2.0 * M_PI * freq / fs, c = 2.0 * cos(w);
    double s1 = 0.0, s2 = 0.0;
    for (size_t i = 0; i < n; i++)
    {
        const double s0 = buf[i * channels + channel] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double re = s1 - s2 * cos(w), im = s2 * sin(w);
    return 2.0 * sqrt(re * re + im * im) / n;
}

/* BS.1770 integrated loudness of frames [from, frames). */
static double Lufs(const float *buf, size_t frames, unsigned channels,
                   uint32_t physical, double fs, size_t from)
{
    vlc_dsp_kweight kw;
    if (vlc_dsp_kweight_Init(&kw, fs, channels, physical) != 0)
        return -INFINITY;

    float *power = malloc(frames * sizeof (float));
    assert(power != NULL);
    vlc_dsp_kweight_Power(&kw, buf, frames, power);

    double acc = 0.0;
    for (size_t i = from; i < frames; i++)
        acc += power[i];
    free(power);
    return VLC_DSP_LUFS_OFFSET
         + 10.0 * log10(acc / (frames - from) + VLC_DSP_POWER_EPSILON);
}

static double Db(double lin)
{
    return 20.0 * log10(lin);
}

/*****************************************************************************
 * Signals
 *****************************************************************************/

static uint32_t lcg = 12345;

static float Noise(void)
{
    lcg = lcg * 1664525u + 1013904223u;
    return ((lcg >> 8) / 8388608.0f) - 1.0f;
}

/* Tone on one channel of a multichannel stream, everything else silent. */
static float *CenterTone(size_t frames, unsigned channels, unsigned index,
                         double amplitude, double freq, double fs)
{
    float *buf = calloc(frames * channels, sizeof (float));
    assert(buf != NULL);
    for (size_t i = 0; i < frames; i++)
        buf[i * channels + index] =
            (float)(amplitude * sin(2.0 * M_PI * freq * i / fs));
    return buf;
}

/* Sine, periodic clicks, a loud section and an fs/4 tone with a phase that
 * puts its peaks between samples: a stress signal for a limiter. */
static float *Stress(size_t frames, double fs, double gain)
{
    float *buf = malloc(frames * 2 * sizeof (float));
    assert(buf != NULL);
    for (size_t i = 0; i < frames; i++)
    {
        const double t = i / fs;
        double s = 0.25 * sin(2.0 * M_PI * 440.0 * t);
        if (t > 1.0 && t < 1.5)
            s *= 6.0;
        if (i % 2400 == 0)
            s += 1.5;
        s += 0.02 * Noise();
        if (t > 2.0 && t < 2.5)
            s += 0.9 * sin(2.0 * M_PI * (fs / 4.0) * t + M_PI / 4.0);
        buf[i * 2] = (float)(gain * s);
        buf[i * 2 + 1] = (float)(gain * (0.7 * s + 0.01 * Noise()));
    }
    return buf;
}

/*****************************************************************************
 * Cases
 *****************************************************************************/

static unsigned failures = 0;

#define CHECK(cond, ...) do { \
    if (!(cond)) { \
        failures++; \
        test_log("FAIL %s:%d: ", __func__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fprintf(stderr, "\n"); \
    } } while (0)

/* Interleaved index of the center channel in a 5.1 WG4 stream. */
#define CENTER_5_1 4

static void DialogDefaults(vlc_object_t *obj)
{
    SetFloat(obj, "dialog-boost", 0.f);
    SetFloat(obj, "dialog-ceiling", -1.f);
    SetFloat(obj, "dialog-highpass", 100.f);
    SetFloat(obj, "dialog-presence", 3.f);
    SetFloat(obj, "dialog-duck", 0.f);
    SetFloat(obj, "dialog-release", 120.f);
    SetFloat(obj, "dialog-lookahead", 5.f);
    SetBool(obj, "dialog-truepeak", false);
}

static void LimiterDefaults(vlc_object_t *obj)
{
    SetFloat(obj, "limiter-input-gain", 0.f);
    SetFloat(obj, "limiter-ceiling", -0.3f);
    SetFloat(obj, "limiter-lookahead", 5.f);
    SetFloat(obj, "limiter-release", 80.f);
    SetFloat(obj, "limiter-hold", 20.f);
    SetBool(obj, "limiter-truepeak", true);
}

/* a1: dialog runs on the 5.1 stream before the stereo downmix, so a boost on
 * the center shows up as the same boost on the downmixed L and R. */
static void TestDialogPreDownmix(vlc_object_t *obj)
{
    const double fs = 48000.0;
    const size_t frames = 2 * 48000;
    const audio_sample_format_t in = Format(48000, AOUT_CHANS_5_1);
    const audio_sample_format_t out = Format(48000, AOUT_CHANS_STEREO);
    float *input = CenterTone(frames, 6, CENTER_5_1, 0.1, 1000.0, fs);

    DialogDefaults(obj);
    LimiterDefaults(obj);

    double rms[2] = { 0.0, 0.0 };
    const float boosts[2] = { 0.f, 12.f };
    for (int k = 0; k < 2; k++)
    {
        SetFloat(obj, "dialog-boost", boosts[k]);
        capture_t cap;
        if (!RunChain(obj, "dialog:limiter", &in, &out, input, frames, &cap))
        {
            failures++;
            continue;
        }
        CHECK(cap.channels == 2, "expected stereo output");
        CHECK(cap.frames == frames,
              "output has %zu frames, input %zu (latency trimming)",
              cap.frames, frames);

        const size_t settle = (size_t)(0.2 * fs);
        rms[k] = Rms(cap.data, cap.frames, 2, 0, settle);

        double max_lr = 0.0;
        for (size_t i = 0; i < cap.frames; i++)
        {
            const double d = fabs(cap.data[i * 2] - cap.data[i * 2 + 1]);
            if (d > max_lr)
                max_lr = d;
        }
        CHECK(max_lr < 1e-6, "L and R differ by %g for a center-only source",
              max_lr);
        CHECK(Peak(cap.data, cap.frames, 2, 0) <= 1.0, "output clips");
        free(cap.data);
    }

    const double gain_db = Db(rms[1] / rms[0]);
    CHECK(fabs(gain_db - 12.0) <= 1.0,
          "center boost of 12 dB measured as %.2f dB after the downmix",
          gain_db);
    free(input);
}

/* a2: a hot center with a big boost is held at the ceiling, which the
 * downmix then scales by 1/sqrt(2). */
static void TestDialogCeiling(vlc_object_t *obj)
{
    const double fs = 48000.0;
    const size_t frames = 2 * 48000;
    const audio_sample_format_t in = Format(48000, AOUT_CHANS_5_1);
    const audio_sample_format_t out = Format(48000, AOUT_CHANS_STEREO);
    float *input = CenterTone(frames, 6, CENTER_5_1, pow(10.0, -3.0 / 20.0),
                              1000.0, fs);

    DialogDefaults(obj);
    SetFloat(obj, "dialog-boost", 18.f);
    SetFloat(obj, "dialog-ceiling", -1.f);

    capture_t cap;
    if (RunChain(obj, "dialog", &in, &out, input, frames, &cap))
    {
        const double ceiling = pow(10.0, -1.0 / 20.0) * M_SQRT1_2;
        const double peak = Peak(cap.data, cap.frames, 2, 0);
        CHECK(peak <= ceiling + 1e-3,
              "downmixed peak %.4f above the scaled ceiling %.4f",
              peak, ceiling);
        CHECK(peak >= 0.5, "downmixed peak %.4f: center was not maximised",
              peak);
        CHECK(cap.frames == frames, "output has %zu frames, input %zu",
              cap.frames, frames);
        free(cap.data);
    }
    else
        failures++;
    free(input);
}

/* a3: on a stereo source the dialog filter refuses to load and the chain
 * passes the audio through untouched. */
static void TestDialogSkippedOnStereo(vlc_object_t *obj)
{
    const size_t frames = 48000;
    const audio_sample_format_t fmt = Format(48000, AOUT_CHANS_STEREO);
    float *input = Stress(frames, 48000.0, 0.5);

    DialogDefaults(obj);

    capture_t cap;
    if (RunChain(obj, "dialog", &fmt, &fmt, input, frames, &cap))
    {
        CHECK(cap.frames == frames, "output has %zu frames, input %zu",
              cap.frames, frames);
        if (cap.frames == frames)
            CHECK(memcmp(cap.data, input, frames * 2 * sizeof (float)) == 0,
                  "stereo audio was modified although dialog must be skipped");
        free(cap.data);
    }
    else
        failures++;
    free(input);
}

/* b: at ratio 1 with no lift and no band gains the three-band split must
 * sum back to a flat response. */
static void TestMultibandFlat(vlc_object_t *obj)
{
    const double fs = 48000.0;
    const size_t frames = 2 * 48000;
    const audio_sample_format_t fmt = Format(48000, AOUT_CHANS_STEREO);
    static const double tones[] = { 100.0, 150.0, 1000.0, 2500.0, 8000.0 };

    float *input = malloc(frames * 2 * sizeof (float));
    assert(input != NULL);
    for (size_t i = 0; i < frames; i++)
    {
        double s = 0.0;
        for (size_t k = 0; k < ARRAY_SIZE(tones); k++)
            s += 0.1 * sin(2.0 * M_PI * tones[k] * i / fs);
        input[i * 2] = input[i * 2 + 1] = (float)s;
    }

    SetFloat(obj, "mbcomp-xover-low", 150.f);
    SetFloat(obj, "mbcomp-xover-high", 2500.f);
    SetFloat(obj, "mbcomp-ratio", 1.f);
    SetFloat(obj, "mbcomp-max-gain", 0.f);
    SetFloat(obj, "mbcomp-attack", 1.f);
    SetFloat(obj, "mbcomp-release", 1.f);
    SetFloat(obj, "mbcomp-gate", -20.f);
    SetFloat(obj, "mbcomp-low-threshold", -15.5f);
    SetFloat(obj, "mbcomp-mid-threshold", -20.5f);
    SetFloat(obj, "mbcomp-high-threshold", -23.f);
    SetFloat(obj, "mbcomp-low-gain", 0.f);
    SetFloat(obj, "mbcomp-mid-gain", 0.f);
    SetFloat(obj, "mbcomp-high-gain", 0.f);

    capture_t cap;
    if (RunChain(obj, "mbcomp", &fmt, &fmt, input, frames, &cap))
    {
        CHECK(cap.frames == frames, "output has %zu frames, input %zu",
              cap.frames, frames);
        if (cap.frames == frames)
        {
            /* One second window starting after 200 ms of settling: every
             * tone is an integer number of cycles in 48000 frames. */
            const size_t from = (size_t)(0.2 * fs), n = 48000;
            for (size_t k = 0; k < ARRAY_SIZE(tones); k++)
            {
                const double a = Tone(input + from * 2, n, 2, 0, tones[k], fs);
                const double b = Tone(cap.data + from * 2, n, 2, 0, tones[k], fs);
                CHECK(fabs(Db(b / a)) <= 0.1,
                      "%.0f Hz changed by %+.3f dB through the flat multiband",
                      tones[k], Db(b / a));
            }
        }
        free(cap.data);
    }
    else
        failures++;
    free(input);
}

/* c: the AGC brings -30 dBFS noise to the -18 LUFS target within 1 LU. */
static void TestAgcConverges(vlc_object_t *obj)
{
    const double fs = 48000.0;
    const audio_sample_format_t fmt = Format(48000, AOUT_CHANS_STEREO);
    const struct { float speed; unsigned seconds; } runs[] =
    {
        { 1.f, 20 },
        { 4.f, 12 },
    };

    SetFloat(obj, "agc-target", -18.f);
    SetFloat(obj, "agc-max-boost", 15.f);
    SetFloat(obj, "agc-max-cut", 20.f);
    SetFloat(obj, "agc-gate", -20.f);

    for (size_t r = 0; r < ARRAY_SIZE(runs); r++)
    {
        const size_t frames = runs[r].seconds * 48000;
        float *input = malloc(frames * 2 * sizeof (float));
        assert(input != NULL);
        /* Uniform noise with an RMS of -30 dBFS. */
        const float amplitude = 0.0316228f * 1.7320508f;
        for (size_t i = 0; i < frames * 2; i++)
            input[i] = amplitude * Noise();

        SetFloat(obj, "agc-speed", runs[r].speed);

        capture_t cap;
        if (RunChain(obj, "agc", &fmt, &fmt, input, frames, &cap))
        {
            CHECK(cap.frames == frames, "output has %zu frames, input %zu",
                  cap.frames, frames);
            const size_t last = cap.frames > 2 * 48000 ? cap.frames - 2 * 48000
                                                       : 0;
            const double lufs = Lufs(cap.data, cap.frames, 2, AOUT_CHANS_STEREO,
                                     fs, last);
            CHECK(fabs(lufs - (-18.0)) <= 1.0,
                  "speed %.0f: last two seconds at %.2f LUFS, target -18",
                  runs[r].speed, lufs);
            free(cap.data);
        }
        else
            failures++;
        free(input);
    }
}

/* d: the limiter never lets a sample over the ceiling, holds the true peak
 * when asked to, and returns exactly as many frames as it was given. */
static void TestLimiterCeiling(vlc_object_t *obj)
{
    static const unsigned rates[] = { 44100, 48000 };
    const double ceiling_db = -1.0;
    const double ceiling = pow(10.0, ceiling_db / 20.0);

    LimiterDefaults(obj);
    SetFloat(obj, "limiter-ceiling", (float)ceiling_db);

    for (size_t r = 0; r < ARRAY_SIZE(rates); r++)
    {
        const double fs = rates[r];
        const size_t frames = 3 * rates[r];
        const audio_sample_format_t fmt = Format(rates[r], AOUT_CHANS_STEREO);
        float *input = Stress(frames, fs, 2.0);

        for (int truepeak = 0; truepeak < 2; truepeak++)
        {
            SetBool(obj, "limiter-truepeak", truepeak != 0);

            capture_t cap;
            if (!RunChain(obj, "limiter", &fmt, &fmt, input, frames, &cap))
            {
                failures++;
                continue;
            }
            CHECK(cap.frames == frames,
                  "%u Hz: output has %zu frames, input %zu",
                  rates[r], cap.frames, frames);

            double peak = 0.0;
            for (unsigned c = 0; c < 2; c++)
            {
                const double p = Peak(cap.data, cap.frames, 2, c);
                if (p > peak)
                    peak = p;
            }
            CHECK(peak <= ceiling + 1e-5,
                  "%u Hz truepeak=%d: sample peak %.6f over ceiling %.6f",
                  rates[r], truepeak, peak, ceiling);
            CHECK(peak >= ceiling * 0.9,
                  "%u Hz truepeak=%d: peak %.4f, limiter not driven",
                  rates[r], truepeak, peak);

            if (truepeak)
            {
                const double tp = vlc_dsp_TruePeak(cap.data, cap.frames, 2);
                CHECK(Db(tp) <= ceiling_db + 0.1,
                      "%u Hz: true peak %.3f dBFS over ceiling %.1f dBFS",
                      rates[r], Db(tp), ceiling_db);
            }
            free(cap.data);
        }
        free(input);
    }
}

int main(void)
{
    test_init();

    const char *const args[] = { "-vvv", "--aout=none", "--vout=none" };
    libvlc_instance_t *vlc = libvlc_new(ARRAY_SIZE(args), args);
    if (vlc == NULL)
        return 1;

    vlc_object_t *obj = VLC_OBJECT(vlc->p_libvlc_int);

    /* What aout_FiltersNew() expects from its owner. */
    SetString(obj, "visual", "");
    SetString(obj, "audio-visual", "none");
    SetBool(obj, "audio-time-stretch", false);

    TestDialogPreDownmix(obj);
    TestDialogCeiling(obj);
    TestDialogSkippedOnStereo(obj);
    TestMultibandFlat(obj);
    TestAgcConverges(obj);
    TestLimiterCeiling(obj);

    libvlc_release(vlc);
    if (failures != 0)
        test_log("%u check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
