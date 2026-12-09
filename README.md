# VLC media player

[![Build](https://github.com/7nihilate/vlc_thunder/actions/workflows/build.yml/badge.svg)](https://github.com/7nihilate/vlc_thunder/actions/workflows/build.yml)

**Download:** Windows x86_64 installers and portable archives are on the
[Releases page](https://github.com/7nihilate/vlc_thunder/releases). The
*nightly* pre-release is rebuilt from every commit on `master`; versioned
releases are listed above it. The binaries are not code-signed.

## Audio DSP in this fork (vlc_thunder)

This fork adds a loudness and dynamics processing chain to VLC's audio output,
ported to C from the [ThunderFox](https://github.com/7nihilate/ThunderFox)
audio enhancer and released under the LGPL 2.1 (or later). The shared DSP
primitives live in `modules/audio_filter/dsp/` (RBJ biquads, Linkwitz-Riley
crossover, BS.1770 K-weighting, a lookahead true-peak brick-wall limiter) and
are used by four audio filter modules:

| Module | What it does | Main settings |
|---|---|---|
| `dialog` | **Dialog clarity.** On surround sources (5.1, 7.1, any layout with a centre channel) it boosts, EQs and brick-wall-limits the centre channel *before* the stereo downmix, so speech stays dense and intelligible on stereo speakers or headphones. Skipped on mono and stereo sources. | `dialog-boost` (dB), `dialog-ceiling`, `dialog-highpass` (Hz, 0 = off), `dialog-presence` (3 kHz peak, dB), `dialog-duck` (attenuate the other channels, dB), `dialog-release`, `dialog-lookahead`, `dialog-truepeak` |
| `agc` | **Auto gain.** BS.1770 loudness-based automatic gain control that levels the programme to a target LUFS. Falls quickly, rises slowly (3 dB/s cap), and a pause gate keeps it from turning up silence or background noise. | `agc-target` (LUFS), `agc-max-boost`, `agc-max-cut`, `agc-speed` (rate multiplier), `agc-gate` (LU below programme) |
| `mbcomp` | **Multiband compressor.** Three-band LR4 split with a feedback gain rider per band: downward compression above the band threshold plus optional upward lift up to `mbcomp-max-gain`. | `mbcomp-xover-low` / `mbcomp-xover-high` (Hz), `mbcomp-ratio`, `mbcomp-max-gain`, `mbcomp-attack` / `mbcomp-release` (multipliers), `mbcomp-{low,mid,high}-threshold`, `mbcomp-{low,mid,high}-gain` |
| `limiter` | **Brick-wall limiter.** Replaces the previous `limiter` module. Lookahead peak limiter with hold, two-stage release and 4x oversampled true-peak detection; `limiter-input-gain` turns it into a maximizer. Its lookahead delay is trimmed from the output so audio/video sync is unchanged. | `limiter-ceiling` (dB), `limiter-lookahead` (ms), `limiter-release`, `limiter-hold`, `limiter-input-gain`, `limiter-truepeak` |

In the Qt interface the filters are under **Tools > Effects and Filters >
Audio Effects**, tabs *Limiter*, *Auto Gain*, *Multiband* and *Dialog*.
Filters enabled there are inserted in processing order (dialog, agc,
equalizer, compressors, limiter last) whatever order the tabs are ticked in.
From the command line:

```sh
# Speech clarity for a 5.1 film folded down to stereo, with a safety limiter
vlc --audio-filter=dialog:limiter movie.mkv

# Full levelling chain
vlc --audio-filter=agc:mbcomp:limiter --agc-target=-16 --limiter-ceiling=-1 file.mkv
```

Every setting is a regular VLC option (`vlc --help --advanced | grep -E
'dialog-|agc-|mbcomp-|limiter-'`) and can be changed live while playing.
The modules are built by both the autotools and meson build systems;
`test/modules/audio_filter/dsp_chain.c` checks the chain end to end
(pre-downmix centre boost, ceiling, flat multiband sum, AGC convergence,
limiter ceiling and latency trimming). The GitHub Actions workflow in
`.github/workflows/build.yml` builds Linux (meson with tests, and autotools)
and a Windows x86_64 installer on every push.

**VLC** is a libre and open source **media player** and **multimedia engine**,
focused on **playing everything**, and **running everywhere**.

**VLC** can play most multimedia files, discs, streams, devices and is also able to
convert, encode, **stream** and manipulate streams into numerous formats.

VLC is used by many over the world, on numerous platforms, for very different use cases.

The **engine of VLC** can be embedded into 3rd party applications, and is called *libVLC*.

**VLC** is part of the [VideoLAN project](https://videolan.org) and
is developed and supported by a community of volunteers.

The VideoLAN project was started at the university [École Centrale Paris](https://www.centralesupelec.fr/) who
relicensed VLC under the GPLv2 license in February 2001. Since then, VLC has
been downloaded **billions** of times.

## License

**VLC** is released under the GPLv2 *(or later)* license.
*On some platforms, it is de facto GPLv3, because of the licenses of dependencies*.

**libVLC**, the engine is released under the LGPLv2 *(or later)* license. \
This allows embedding the engine in 3rd party applications, while letting them to be licensed under other licenses.

# Platforms

VLC is available for the following platforms:
- [Windows] *(from 7 and later, including UWP platforms and all versions of Windows 10)*
- [macOS] *(10.10 and later)*
- [GNU/Linux] and affiliated
- [BSD] and affiliated
- [Android] *(4.2 and later)*, including Android TV and Android Auto
- [iOS] *(9 and later)*, including AppleTV and iPadOS
- Haiku, OS/2 and a few others.

[Windows]: https://www.videolan.org/vlc/download-windows.html
[macOS]: https://www.videolan.org/vlc/download-macosx.html
[GNU/Linux]: https://www.videolan.org/vlc/#download
[BSD]: https://www.videolan.org/vlc/download-freebsd.html
[Android]: https://www.videolan.org/vlc/download-android.html
[iOS]: https://www.videolan.org/vlc/download-ios.html

Not all platforms receive the same amount of care, due to our limited resources.

**Nota Bene**: The [Android app](https://code.videolan.org/videolan/vlc-android/) and
the [iOS app](https://code.videolan.org/videolan/vlc-ios/) are located in different repositories
than the main one.

# Contributing & Community

**VLC** is maintained by a community of people, and VideoLAN is not paying any of them.\
The community is composed of developers, helpers, maintainers, designers and writers that want
this open source project to thrive.

The main development of VLC is done in the C language, but this repository also contains
plenty of C++, Obj-C, asm and Rust.

Other repositories linked to vlc are done in languages including Kotlin/Java [(Android)](https://code.videolan.org/videolan/vlc-android/),
Swift [(iOS)](https://code.videolan.org/videolan/vlc-ios/), and C# [(libVLCSharp)](https://code.videolan.org/videolan/libvlcsharp/).

We need help with the following tasks:
- Coding
- Packaging for Windows, macOS and Linux distributions
- Technical writing for the documentation
- Design
- Support
- Community management and communication.

Please contribute :)

We are on IRC. You can find us on the **#videolan** channel on *[Libera.chat]*.

[Libera.chat]: https://libera.chat

## Contributions

Contributions are now done through Merge Requests on our [GitLab repository](https://code.videolan.org/videolan/vlc/).

CI and discussions should be resolved before a Merge Request can be merged.

# libVLC

**libVLC** is an embeddable engine for 3rd party applications and frameworks.

It runs on the same platforms as VLC *(and sometimes on more)* and can provide playback,
streaming and conversion of multimedia files and streams.


**libVLC** has numerous bindings for other languages, such as C++, Python and C#.

# Support

## Links

Some useful links that might help you:

- [VLC web site](https://www.videolan.org/vlc/)
- [Support](https://www.videolan.org/support/)
- [Forums](https://forum.videolan.org/)
- [Wiki](https://wiki.videolan.org/)
- [Developer's Corner](https://wiki.videolan.org/Developers_Corner)
- [VLC hacking guide](https://wiki.videolan.org/Hacker_Guide)
- [Bugtracker](https://code.videolan.org/videolan/vlc/-/issues)
- [VideoLAN web site](https://www.videolan.org/)

## Source Code sitemap
```
ABOUT-NLS          - Notes on the Free Translation Project.
AUTHORS            - VLC authors.
COPYING            - The GPL license.
COPYING.LIB        - The LGPL license.
INSTALL            - Installation and building instructions.
NEWS               - Important modifications between the releases.
README             - Project summary.
THANKS             - VLC contributors.

bin/               - VLC binaries.
bindings/          - libVLC bindings to other languages.
compat/            - compatibility library for operating systems missing
                     essential functionalities.
contrib/           - Facilities for retrieving external libraries and building
                     them for systems that don't have the right versions.
doc/               - Miscellaneous documentation.
extras/analyser    - Code analyser and editor specific files.
extras/buildsystem - Different build system specific files.
extras/misc        - Files that don't fit in the other extras/ categories.
extras/package     - VLC packaging specific files such as spec files.
extras/tools/      - Facilities for retrieving external building tools needed
                     for systems that don't have the right versions.
include/           - Header files.
lib/               - libVLC source code.
modules/           - VLC plugins and modules. Most of the code is here.
po/                - VLC translations.
share/             - Common resource files.
src/               - libvlccore source code.
test/              - Testing system.
```
