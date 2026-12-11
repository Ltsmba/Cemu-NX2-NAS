# Third-party notices

Cemu NAS release builds (`cemu-nx2.nro`) contain the launcher and two emulator cores: Drako3D
and Vulkan. This file lists the third-party code that is built into them and the license of
each part. The licenses apply to the parts they cover. See each project, or the license file
named here, for the full text.

Cemu itself is licensed under the [Mozilla Public License 2.0](LICENSE.txt). Because the
release combines it with GPL-licensed code (the first table below), release builds as a
whole are distributed under the [GNU GPL v3.0 or later](LICENSE.GPLv3.txt).

## GPL-licensed components

| Component | License | Where |
|---|---|---|
| lsfg-vk (by PancakeTAS) | GPL-3.0-or-later | `third_party/lsfg-vk`; frame generation, Vulkan core |
| lsfg-deko3d (by PalindromicBreadLoaf) | GPL-3.0-or-later | `third_party/lsfg-deko3d`; frame generation, Drako3D core |
| [tailscale-nx](https://github.com/UnderwaterOverground/tailscale-nx) native driver and runtime | GPL-2.0-or-later | `dependencies/tsnx` (`LICENSE`, `README.md`); Tailscale in the launcher and both cores |
| [FFmpeg](https://ffmpeg.org) 7.1 (libavcodec, libavutil, libswresample, libswscale) | GPL-2.0-or-later (built with `--enable-gpl`) | devkitPro package `switch-ffmpeg`; video decoding, both cores |

## Graphics and shaders

| Component | License | Where |
|---|---|---|
| [drako3d](https://github.com/ouncebrew/drako3d) (fincs, PalindromicBreadLoaf) | zlib | built by `dist/switch/deps/build_drako3d_switch2.sh`; **modified**: the change is `dist/switch/deps/drako3d/drako3d-max-free-ranges.patch`. Drako3D core |
| [uam2](https://github.com/ouncebrew/uam2) runtime (`libuam2rt`), including Mesa | zlib (uam2), MIT (Mesa) | `dependencies/uam2rt` (`LICENSE`, `README.md`); Drako3D core |
| OunceVK (Mesa NVK for the Switch 2) | MIT | devkitPro package `ouncevk`; Vulkan core and the launcher's EGL/OpenGL |
| [glslang](https://github.com/KhronosGroup/glslang) | BSD-3-Clause and others (see its `LICENSE.txt`) | fetched at build time; both cores |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | Apache-2.0 | fetched at build time; Drako3D core |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Apache-2.0 / MIT | `dependencies/Vulkan-Headers` |

## Tailscale engine parts

| Component | License | Where |
|---|---|---|
| tailscale-nx Rust engine (`dependencies/tsnx/lib/libtsnx_ffi.a`), built with one change published at [Ltsmba/tailscale-nx, branch `cemu-nas`](https://github.com/Ltsmba/tailscale-nx/tree/cemu-nas) | BSD-3-Clause | `dependencies/tsnx/LICENSE.crates`; how it is built: `dependencies/tsnx/README.md` |
| [tailscale-rs](https://github.com/tailscale/tailscale-rs) (ported to `no_std`) | BSD-3-Clause, plus `PATENTS` | `dependencies/tsnx/LICENSE.tailscale-rs`, `PATENTS.tailscale-rs` |
| Rust crates used by the engine | MIT, Apache-2.0, BSD, ISC or Zlib (per crate) | listed in `dependencies/tsnx/THIRD_PARTY_NOTICES.md`; texts in `dependencies/tsnx/LICENSE.crates` |
| [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki | MIT | launcher, Tailscale sign-in QR code |

## Network, storage and compression

| Component | License | Where |
|---|---|---|
| [libsmb2](https://github.com/sahlberg/libsmb2) by Ronnie Sahlberg | LGPL-2.1-or-later | fetched at build time; SMB shares, launcher and both cores |
| [curl](https://curl.se) | curl license (MIT-style) | devkitPro package `switch-curl` |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 2.28 | Apache-2.0 | devkitPro package `switch-mbedtls` |
| [zlib](https://zlib.net) | zlib | devkitPro package `switch-zlib` |
| [Zstandard](https://github.com/facebook/zstd) | BSD-3-Clause (used under BSD; the project is also available under GPL-2.0) | devkitPro package `switch-libzstd` |
| [ZArchive](https://github.com/Exzap/ZArchive) | MIT-0 | `dependencies/ZArchive` |

## Emulator libraries

| Component | License | Where |
|---|---|---|
| [Boost](https://www.boost.org) 1.86 (program_options) | BSL-1.0 | built by `dist/switch/deps/build_boost.sh`, with `dist/switch/patches/boost-1.86.0-switch.patch` |
| [{fmt}](https://github.com/fmtlib/fmt) | MIT | fetched at build time |
| [GLM](https://github.com/g-truc/glm) | MIT | fetched at build time |
| [pugixml](https://pugixml.org) | MIT | fetched at build time |
| [RapidJSON](https://github.com/Tencent/rapidjson) | MIT | fetched at build time |
| [Dear ImGui](https://github.com/ocornut/imgui) | MIT | `dependencies/imgui` |
| [xbyak_aarch64](https://github.com/fujitsu/xbyak_aarch64) | Apache-2.0 | `dependencies/xbyak_aarch64` |
| ih264d (Android Open Source Project) | Apache-2.0 | `dependencies/ih264d` (`NOTICE`) |
| [dav1d](https://code.videolan.org/videolan/dav1d) | BSD-2-Clause | devkitPro package `switch-dav1d` |
| [libpng](http://www.libpng.org/pub/png/libpng.html) | libpng license | devkitPro package `switch-libpng` |

## Launcher

| Component | License | Where |
|---|---|---|
| [SDL2](https://www.libsdl.org), SDL2_image, SDL2_ttf | zlib | devkitPro packages `switch-sdl2`, `switch-sdl2_image`, `switch-sdl2_ttf` |
| [FreeType](https://freetype.org) | FreeType License (used under FTL; the project is also available under GPL-2.0-or-later) | devkitPro package `switch-freetype` |
| [HarfBuzz](https://harfbuzz.github.io) | Old MIT | devkitPro package `switch-harfbuzz` |
| [libjpeg-turbo](https://libjpeg-turbo.org) | IJG, BSD-3-Clause, zlib | devkitPro package `switch-libjpeg-turbo` |
| [libwebp](https://chromium.googlesource.com/webm/libwebp) | BSD-3-Clause | devkitPro package `switch-libwebp` |
| [bzip2](https://sourceware.org/bzip2/) | bzip2 license (BSD-style) | devkitPro package `switch-bzip2` |
| nx-hbloader (forwarder) | ISC | `switch_launcher/fwd/LICENSE.md` |

## Platform and toolchain

| Component | License | Where |
|---|---|---|
| [libnx](https://github.com/switchbrew/libnx) | ISC | devkitPro package `libnx` |
| libounce (Switch 2 runtime) | ISC, MIT | devkitPro package `libounce` |
| libkaihen | ISC | devkitPro package `libkaihen` |
| newlib (C library) | BSD-style licenses | devkitA64 toolchain |
| libstdc++ and libgcc | GPL-3.0 with the GCC Runtime Library Exception | devkitA64 toolchain |

Packages named "devkitPro package" are installed with devkitPro's `pacman`. "Fetched at build
time" means CMake downloads the source at a pinned revision (see `cmake/`). Everything needed
to build a release, including our changes to tailscale-nx and drako3d, is public.
