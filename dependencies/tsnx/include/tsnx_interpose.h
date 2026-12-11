// SPDX-License-Identifier: GPL-2.0-or-later
// Part of Cemu-NX2 NAS. Uses tailscale-nx's socket virtualization layer.

// Tailscale's socket virtualization, for Cemu.
//
// Upstream reaches this layer by preloading a library, which the Switch has no
// equivalent of. So instead the socket calls are #defined to their tsnx_*
// wrappers: any translation unit that includes this header before <sys/socket.h>
// has its socket()/connect()/... calls routed through VSock, and every other
// translation unit is untouched.
//
// That is what keeps the SMB read path unchanged. libsmb2 is fetched and compiled
// from source into Cemu's build tree, so adding this header to ITS include path
// virtualizes its sockets without editing libsmb2 -- and Cemu's own code, which
// does not include this header, keeps calling libnx directly.
//
// When Tailscale is off, Layer() returns null and every wrapper falls through to
// libnx:
//
//     tsnx::VSock *v = Layer();
//     if (!v) return REAL(socket)(d, t, p);
//
// so a LAN share behaves identically whether or not the toggle is on, and the
// routing is per-destination: 100.64.0.0/10 goes through the tunnel, everything
// else stays on a raw Horizon socket.
#ifndef CEMU_TSNX_INTERPOSE_H
#define CEMU_TSNX_INTERPOSE_H

#include <memory>

#include "runtime.hpp"

namespace tsnx
{
class VSock;
}

// Hand over a started runtime; its sockets are now virtualized. Safe to call
// twice, and safe when the runtime is null (Tailscale off).
void tsnx_interpose_attach(std::unique_ptr<tsnx::Runtime> runtime);

// Stop virtualizing. The runtime is released here, so no thread outlives it.
void tsnx_interpose_detach();

// Whether the layer is live -- for logging, and for callers that want to know.
bool tsnx_interpose_active();

#endif  // CEMU_TSNX_INTERPOSE_H