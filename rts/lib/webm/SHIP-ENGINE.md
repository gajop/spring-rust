# WebM playback

The host decodes a single SDR 4:2:0 AV1 track with optional mono/stereo Opus.
Files must include duration and fit 512 MiB, 4096 pixels per axis and 15 minutes.
The worker holds compressed input, PCM and a bounded queue of RGBA frames.
Use NASM 2.15+ for dav1d x86-64 SIMD. Without NASM the same decoder builds in C.

Vendored source subsets for x86-64 Linux and MinGW, with upstream notices retained.

* [dav1d 1.5.3](https://downloads.videolan.org/pub/videolan/dav1d/1.5.3/dav1d-1.5.3.tar.xz)
  BSD-2-Clause, SHA256 732010aa5ef461fa93355ed2c6c5fedb48ddc4b74e697eaabe8907eaeb943011.
  Meson release static library configuration headers for Linux and the x86_64-w64-mingw32
  cross file. HAVE_ASM can be overridden and TRIM_DSP_FUNCTIONS follows it.
* [Opus 1.5.2](https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz)
  BSD-3-Clause, SHA256 65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1.
  Portable float sources from the upstream Makefile lists.
* [nestegg](https://github.com/kinetiknz/nestegg/tree/767aab25013acefbdcc6d68a2a7a2c9081303e3f)
  ISC, git archive HEAD SHA256 321f35b10887ed63e797669961f0ef2810ac5ab84054878f9a3b3f551140f6a9.
  Public header and demuxer source.
