# Cemu-NX2 NAS: Wii U emulator for Nintendo Switch 2 with NAS and Tailscale support

[![Latest release](https://img.shields.io/github/v/release/Ltsmba/Cemu-NX2-NAS?label=release)](https://github.com/Ltsmba/Cemu-NX2-NAS/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/Ltsmba/Cemu-NX2-NAS/total)](https://github.com/Ltsmba/Cemu-NX2-NAS/releases)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/release%20license-GPL--3.0--or--later-blue)](#license)

**Play your Wii U library on the Nintendo Switch 2 straight from your NAS or PC, at home over
your network share or anywhere through built-in Tailscale.**

Cemu-NX2 NAS is a fork of [Cemu-nx](https://github.com/NaGaa95/Cemu-nx) by naga, the Switch port
of the [Cemu](https://github.com/cemu-project/Cemu) Wii U emulator. It runs on the Nintendo
Switch 2 with kaiHEN. Instead of copying games to the microSD card, you keep them on a NAS or PC
and Cemu loads them over SMB (Windows file sharing).

**[Download the latest release](https://github.com/Ltsmba/Cemu-NX2-NAS/releases/latest)**: one
file, `cemu-nx2.nro`. See [Install](#install).

![The Network screen: Tailscale sign-in, on/off switch and status](docs/images/network-tailscale.png)

### What this fork adds

- **Reliable game loading from network shares.** Add your NAS or PC share under
  Settings › Library & storage › SMB network shares. .wux and other disc images now load
  reliably over the network, even over Wi-Fi.
- Various fixes to SMB transfer speed to allow loading/streaming a game via SMB/Tailscale.
- **Built-in Tailscale.** Sign in from Settings › Network by scanning a QR code with your
  phone. Your home library is then available wherever the Switch 2 has internet.
- **Two renderers:** Drako3D (the default) and Vulkan (NVK).
- A game counter now displays total indexed games in the upper right.
- Cover art downloading now shows a progress indicator.

### Install

This fork runs on the Nintendo Switch 2 (kaiHEN) only. Put `cemu-nx2.nro` in
`sdmc:/switch/cemu/`, replacing the stock Cemu-nx file. Your settings, keys and game
library are kept. On the Switch the app is listed as "Cemu NAS". New versions of this fork
are offered in the app under Settings › Check for updates.

**Renderers:** the Switch 2 build has two renderers, **Drako3D** (the default) and
**Vulkan (NVK)**. Choose one under Settings › Graphics › Renderer, or per game in that game's
settings. The OpenGL renderers of stock Cemu-nx are not included. If a game or your global settings used OpenGL, the app switches it
to Drako3D automatically.

### Setup

**Playing from a network share**
1. Share the folder with your games from your NAS or PC (SMB / Windows file sharing).
2. On the Switch 2, go to Settings › Library & storage › SMB network shares and add the
   share: its address, the folder, and your user name and password.
3. Your games appear in the library.

**Playing remotely with Tailscale**
1. Install [Tailscale](https://tailscale.com/download) on your NAS or PC and sign in.
2. On the Switch 2, go to Settings › Network › Sign in, scan the QR code with your phone
   and sign in to the same Tailscale account.
3. Add your share using the NAS's Tailscale address (it starts with `100.`) instead of its
   home network address.

A direct Tailscale connection is recommended; a DERP connection is not. (DERP is Tailscale's
fallback: when two devices can't connect directly, their traffic is passed through Tailscale's
shared relay servers, which is much slower.) 100 Mbit upload speed or better is recommended
for Tailscale usage.

## Download

Download the latest Cemu-NX2 NAS release from this repository's
[Releases page](https://github.com/Ltsmba/Cemu-NX2-NAS/releases).

For Cemu on Windows, Linux and Mac, see the official
[Cemu releases](https://github.com/cemu-project/Cemu/releases/).

## About Cemu

[![Build Process](https://github.com/cemu-project/Cemu/actions/workflows/build.yml/badge.svg)](https://github.com/cemu-project/Cemu/actions/workflows/build.yml)
[![Discord](https://img.shields.io/discord/286429969104764928?label=Cemu&logo=discord&logoColor=FFFFFF)](https://discord.gg/5psYsup)

Cemu is a Wii U emulator that is able to run most Wii U games and homebrew in a playable state.
It's written in C/C++ and is being actively developed with new features and fixes. The official
Cemu runs on 64-bit Windows, Linux and macOS; this fork is for the Nintendo Switch 2 only.

### Links:
 - [Open Source Announcement](https://www.reddit.com/r/cemu/comments/wwa22c/cemu_20_announcement_linux_builds_opensource_and/)
 - [Official Website](https://cemu.info)
 - [Compatibility List/Wiki](https://wiki.cemu.info/wiki/Main_Page)
 - [Official Subreddit](https://reddit.com/r/Cemu)
 - [Official Discord](https://discord.gg/5psYsup)
 - [Setup Guide](https://cemu.cfw.guide)

#### Other relevant repositories:
 - [Cemu-Language](https://github.com/cemu-project/Cemu-Language)
 - [Cemu's Community Graphic Packs](https://github.com/cemu-project/cemu_graphic_packs)

## Build Instructions

To compile Cemu yourself on Windows, Linux or macOS, view [BUILD.md](/BUILD.md).
The Switch 2 build is described in [dist/switch/README.md](/dist/switch/README.md). The Tailscale
engine is included prebuilt; rebuilding it needs Rust, see [dependencies/tsnx/README.md](/dependencies/tsnx/README.md).

## Issues

Problems with the NAS or Tailscale features of this fork should be filed in this
repository's [Issues](https://github.com/Ltsmba/Cemu-NX2-NAS/issues), not with the Cemu team.

Issues with the emulator itself should be filed using [GitHub Issues](https://github.com/cemu-project/Cemu/issues).  
The old bug tracker can be found at [bugs.cemu.info](https://bugs.cemu.info) and still contains relevant issues and feature suggestions.

## Contributing

If you want to contribute you can take a look at our [contribution guidelines](/CONTRIBUTING.md).

## License
Cemu is licensed under the [Mozilla Public License 2.0](/LICENSE.txt). Files in the `dependencies` and
`third_party` directories, and some individual files in `src`, are excepted: they stay under their
original licenses, as stated in each file's header or in the license file next to it.

**Release builds of Cemu-NX2 NAS are distributed under the [GNU GPL v3.0 or later](/LICENSE.GPLv3.txt).**
The `.nro` you download combines Cemu (MPL 2.0) with GPL-licensed code:

| Component | License | What it does |
|---|---|---|
| lsfg-vk (by PancakeTAS) / lsfg-deko3d | GPL-3.0-or-later | frame generation (already part of upstream Cemu-nx) |
| [tailscale-nx](https://github.com/UnderwaterOverground/tailscale-nx) engine | GPL-2.0-or-later | the built-in Tailscale connection |
| [FFmpeg](https://ffmpeg.org), built with `--enable-gpl` | GPL-2.0-or-later | video decoding (already part of upstream Cemu-nx) |

MPL 2.0 allows Cemu to be combined with these, so the combined program is GPL-3.0-or-later.
The source code is unaffected: each file keeps its own license.

**Source code:** everything needed to build a release is in this repository. Our changes to the
Tailscale engine are on the `cemu-nas` branch of [Ltsmba/tailscale-nx](https://github.com/Ltsmba/tailscale-nx/tree/cemu-nas).

Three other components have notes of their own:
- **drako3d**: zlib license, built with one small patch. The patch is in `dist/switch/deps/drako3d/`.
- **libuam2rt**: zlib and MIT. Its license and build notes are in `dependencies/uam2rt/`.
- **tailscale-rs**: BSD-3-Clause. Its license file is in `dependencies/tsnx/`.

[THIRD_PARTY_NOTICES.md](/THIRD_PARTY_NOTICES.md) lists every component and its license.

## Credits

- [NaGaa95](https://github.com/NaGaa95/Cemu-nx): Cemu-nx, the Switch port this fork is built on
- The [Cemu team](https://github.com/cemu-project/Cemu): Cemu itself
- [TheAJLive](https://github.com/TheAJLive/Cemu-NX2): Cemu-NX2, Switch 2 port work
- [UnderwaterOverground](https://github.com/UnderwaterOverground/tailscale-nx): tailscale-nx, the Tailscale engine for Switch homebrew
- [Tailscale](https://tailscale.com), [libsmb2](https://github.com/sahlberg/libsmb2) by Ronnie Sahlberg,
  and the [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki

## About the code

The changes in this fork were written with AI assistance and tested on a real Switch 2 with a
real game library, over both a home network and Tailscale. Bug reports are welcome.
