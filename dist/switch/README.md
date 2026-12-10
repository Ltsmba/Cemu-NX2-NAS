# Nintendo Switch build

The launcher and runtime use the lowercase directory `sdmc:/switch/cemu/`.
Install the final `cemu.nro` as `sdmc:/switch/cemu/cemu.nro`.

## Switch 2: Cemu NAS

Cemu NAS builds only from public components; the private Switch 2 Mesa SDK is not needed.

You need:

- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitA64, on Windows (its MSYS2 shell) or
  Linux, and the packages listed in `dist/switch/deps/install_devkitpro_packages.sh`.
- [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), for the Switch 2 packages `libounce`,
  `libkaihen` and `ouncevk`.
- [drakotools](https://github.com/ouncebrew/drakotools) (`drakodef` and `drakomme`) on `PATH`, to build drako3d.
- A checkout path without spaces (devkitPro's `make` splits paths at spaces).

Then, from the repository root:

```sh
bash dist/switch/setup_dependencies.sh --skip-nvk   # submodules and Boost
BUILD_JOBS=8 ./build_switch2_all.sh
```

The result is `switch_launcher/cemu-nx2.nro`, the launcher with both cores inside it. Copy it to
`sdmc:/switch/cemu/`.

What the build does without the SDK:

- **Drako3D core:** compiles shaders with libuam2rt (`dependencies/uam2rt`). It links drako3d with one patch
  (`dist/switch/deps/drako3d/`). The first build compiles that drako3d and installs it into
  `$DEVKITPRO/libounce`, replacing the `libdrako3d.a` there, and CMake refuses any other drako3d library.
  Without the patch, games on Drako3D close a few seconds after they start.
- **Vulkan core:** links the `ouncevk` driver, prepared by `dist/switch/localize_ouncevk.sh`. OpenGL is not built.
- **Launcher:** takes EGL/GL from `ouncevk`, and links the Tailscale engine and SMB library from the Vulkan
  core's build (`build_switch2`).

The launcher's version is `RELEASE_VERSION` (default `1.5.0-NAS`). The cores' version is `CORE_VERSION`
(default `1.3.4`, the Cemu-nx release this fork is based on).

## Unified Mesa SDK

Extract the complete Mesa 26.2.0 Switch unified SDK into
`dependencies/switch_mesa_vulkan/`, then verify it with:

```sh
./dist/switch/deps/prepare_nvk.sh --check
```

The private driver payload is ignored by Git. The build localizes its archives
into one link object shared by native Vulkan and Zink, while native NVC0 and
Zink OpenGL are linked from the same SDK. The resulting core contains all three
rendering backends.

## LSFG-VK

LSFG support is built from `third_party/lsfg-vk`. Supply your own compatible
`Lossless.dll` at `sdmc:/switch/cemu/lsfg/Lossless.dll`. Enable LSFG preparation
in **Settings > Frame Generation**, then enable frame generation at runtime from
the in-game quick menu. It always starts disabled for each game.

The vendored LSFG-VK code is GPL-3.0-or-later; see
`third_party/lsfg-vk/LICENSE.md`.

## Build

Install the NTFS portlib along with your existing devkitPro dependencies:

```sh
dkp-pacman -S switch-ntfs-3g
```

Use `pacman` instead of `dkp-pacman` in devkitPro MSYS2. Both the core and
launcher require this package; CMake reports a missing dependency at configure
time. Then build both with:

```sh
BUILD_JOBS=18 ./build_switch_all.sh
```

The finished all-in-one launcher is `switch_launcher/cemu.nro`.

## USB HDD storage

FAT12/16/32, exFAT and NTFS drives are supported in both the SDL launcher and
the emulator. Select the drive in the existing USB file browser and add your
game folder as usual. The drive label includes its filesystem type. NTFS uses
the pinned libusbhsfs backend and the devkitPro NTFS-3G portlib, following
[Sphaira PR #361](https://github.com/NaGaa95/sphaira/pull/361). The existing
UASP transport and BOT fallback also apply to NTFS.

NTFS volumes mount with journal recovery and hidden-file browsing enabled.
Access-time updates are disabled to avoid metadata writes during game reads.
System files stay hidden and file read-only attributes are respected. Volumes
left hibernated by Windows are not forced to mount: fully shut down Windows
and safely eject the drive before connecting it. Use the launcher's **Safely
eject USB drive** action before unplugging it from the Switch.

NTFS support links the GPL-2.0-or-later NTFS-3G library; see the upstream
[libusbhsfs licensing notes](https://github.com/ITotalJustice/libusbhsfs#licensing).
EXT2/3/4 support remains disabled.

## Launcher updates

The SDL launcher checks the latest published release from
`NaGaa95/Cemu-nx`. Upload the all-in-one launcher as a `.nro` release asset;
`cemu.nro` is preferred when a release contains more than one NRO.

Set `RELEASE_VERSION` to the GitHub tag when making a release:

```sh
RELEASE_VERSION=1.3.4 BUILD_JOBS=18 ./build_switch_all.sh
```

The updater requires GitHub's SHA-256 asset digest and validates both the
digest and NRO structure before replacing the installed launcher.
