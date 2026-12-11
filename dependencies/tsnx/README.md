# tsnx: the Tailscale engine used by Cemu-NX2 NAS

This folder holds the parts of [tailscale-nx](https://github.com/UnderwaterOverground/tailscale-nx)
by UnderwaterOverground that Cemu-NX2 NAS builds into the Switch 2 binaries, plus two small
files of our own that connect it to Cemu.

## Where each file comes from

Upstream paths are relative to tailscale-nx at version 1.4.2 (commit `83749b9`).

| File | Origin | Licence |
|---|---|---|
| `lib/libtsnx_ffi.a` | Built from `crates/` (the Rust engine), with one change: see below | BSD-3-Clause ([LICENSE.crates](LICENSE.crates)); includes tailscale-rs ([LICENSE.tailscale-rs](LICENSE.tailscale-rs), [PATENTS.tailscale-rs](PATENTS.tailscale-rs)) and the crates listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) |
| `include/tsnx.h` | `crates/tsnx-ffi/include/tsnx.h`, unmodified | BSD-3-Clause |
| `include/tsnx_app.h`, `tsnx_dns.h`, `tsnx_driver.h`, `tsnx_drop.h`, `tsnx_ssl.h` | `native/driver/`, unmodified | GPL-2.0-or-later ([LICENSE](LICENSE)) |
| `src/tsnx_app.c`, `tsnx_dns.c`, `tsnx_driver.c`, `tsnx_drop.c`, `tsnx_ssl.c`, `tsnx_ssl_roots.inc` | `native/driver/`, unmodified | GPL-2.0-or-later |
| `include/runtime.hpp` | `native/runtime/runtime.hpp`, unmodified | GPL-2.0-or-later |
| `src/runtime.cpp` | `native/runtime/runtime.cpp`, **modified** (see the notice at the top of the file) | GPL-2.0-or-later |
| `src/vsock.cpp`, `src/vsock.hpp` | `native/vsock/`, unmodified | GPL-2.0-or-later |
| `src/tsnx_interpose.cpp` | Based on `native/interpose/interpose.cpp`, **modified** (see the notice at the top of the file) | GPL-2.0-or-later |
| `include/tsnx_interpose.h`, `include/tsnx_smb2_sockets.h` | New, written for Cemu-NX2 NAS | GPL-2.0-or-later |

## The change to the engine

The engine archive is built from tailscale-nx `83749b9` with one change, commit
[`33cf9f2`](https://github.com/Ltsmba/tailscale-nx/commit/33cf9f20b606af7c79c65bee855b793c536b81d7)
on the `cemu-nas` branch of [Ltsmba/tailscale-nx](https://github.com/Ltsmba/tailscale-nx/tree/cemu-nas): `crates/tsnx-core/src/netstack.rs`
raises the Horizon build's TCP receive buffer (`TCP_RX`) from 32 KB to 2 MB. Without it, a
single connection over the tailnet tops out at a few Mbit/s.

## Building `libtsnx_ffi.a`

Cemu's build is CMake with devkitA64 and does not run Cargo, so the engine is built
separately and the resulting archive is kept here. From a tailscale-nx checkout, with a
nightly Rust toolchain (the archive here was built with `nightly-2026-09-25`) and its
`rust-src` component:

```
cargo build -p tsnx-ffi --release \
    --target aarch64-nintendo-switch-freestanding -Zbuild-std=core,alloc
aarch64-none-elf-strip --strip-debug \
    target/aarch64-nintendo-switch-freestanding/release/libtsnx_ffi.a
```

Then copy the archive to `lib/`. Setting `RUSTFLAGS` replaces the flags in tailscale-nx's
`.cargo/config.toml`, so if you set it (for example to add `--remap-path-prefix`), also
pass `--cfg chacha20_force_neon`, or WireGuard encryption runs without NEON.
