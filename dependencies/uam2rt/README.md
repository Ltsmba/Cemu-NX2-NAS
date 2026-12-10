# libuam2rt (Switch 2 shader compiler)

The drako3d core (`CEMU_SWITCH_DEKO3D_RUNTIME=ON`) compiles Wii U shaders at run time.
On the Switch 2 that takes a compiler for its Ampere GPU (SM 8.6). This folder holds
`libuam2rt`, the run-time library of **UAM2**, drako3d's shader compiler:

- Upstream: https://github.com/ouncebrew/uam2 (the revision is in `REVISION`)
- Licence: zlib (UAM2) and MIT (Mesa); see `LICENSE`
- Built from Mesa 26.3.0 (NIR, SPIR-V front end and NAK, Mesa's Rust shader compiler for
  NVIDIA GPUs), unchanged apart from uam2's own patches in `subprojects/packagefiles/mesa/`

| File | What it is |
| --- | --- |
| `lib/libuam2rt.a` | the library, as uam2's `-Druntime=true` build installs it |
| `include/uam2rt.h` | its interface (`uam2rt_init`, `uam2rt_compile_spirv`) |
| `REVISION` | the uam2 commit it was built from |
| `LICENSE` | uam2's licence, which includes Mesa's |

libuam2rt takes SPIR-V. Cemu's drako3d renderer and lsfg-deko3d hand their shaders to
`src/Cafe/HW/Latte/Renderer/Deko3D/UamBridgeSwitch2.cpp` as GLSL, which glslang compiles to
SPIR-V first. (NaGaa95's upstream build links a private Switch 2 Mesa SDK whose uam2rt takes
GLSL; this public library is what makes the drako3d core buildable without it.)

## Building it

Following uam2's README, with devkitPro's devkitA64 and libounce (ounce-devkit), meson >= 1.7,
ninja, a nightly Rust with `rust-src`, bindgen and cbindgen (with libclang), python3 with
mako, flex and bison:

1. Build a Rust standard library for uam2's `aarch64-switch2-horizon` target
   (`cross/rust/build-std-sysroot.sh` in uam2).
2. `meson setup build-switch2 --cross-file cross/switch2.cross -Druntime=true`
3. `ninja -C build-switch2 install`, then copy `lib/libuam2rt.a` and `include/uam2rt.h` here.

Or point CMake at an installed copy: `-DUAM2RT_ROOT=$DEVKITPRO/portlibs/switch2`.
