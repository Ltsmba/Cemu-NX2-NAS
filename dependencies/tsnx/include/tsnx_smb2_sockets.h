// SPDX-License-Identifier: GPL-2.0-or-later
// Part of Cemu-NX2 NAS. Uses tailscale-nx's socket virtualization layer.

// Route libsmb2's socket calls through Tailscale's virtualization layer.
//
// Upstream reaches this layer by preloading a library (LD_PRELOAD /
// DYLD_INSERT_LIBRARIES), which the Switch has no equivalent of. So instead the
// socket calls are #defined to their tsnx_* wrappers, and this header is
// force-included into LIBSMB2's compilation only -- nothing else in Cemu sees it.
//
// The effect is narrow and deliberate. libsmb2 is fetched and compiled from
// source, so its sockets are virtualized at compile time; Cemu's own code, and
// every other dependency, keeps calling libnx directly. That is what preserves
// "the SMB read path needs no changes": the only thing that knows Tailscale
// exists is libsmb2's compilation.
//
// When Tailscale is off, Layer() returns null and every wrapper falls through:
//
//     tsnx::VSock *v = Layer();
//     if (!v) return REAL(socket)(d, t, p);
//
// so a LAN share behaves identically whether or not the toggle is on. And the
// routing is per-destination, not per-process: 100.64.0.0/10 and the tailnet's
// fd7a:115c:a1e0::/48 go through the tunnel, while everything else -- including
// subnet routes that overlap the console's own LAN -- stays on a raw Horizon
// socket. One share on the LAN and another on the tailnet can therefore be live
// at the same time, each on its own faster path.
//
// IT MUST BE COMPILABLE AS C. -include applies to EVERY translation unit in the
// target, including aes.c and alloc.c -- which are C, not C++. So this header
// includes no C++ at all: no <memory>, no runtime.hpp, no tsnx::VSock. It
// declares the wrappers and #defines the names, and nothing else.
#ifndef CEMU_TSNX_SMB2_SOCKETS_H
#define CEMU_TSNX_SMB2_SOCKETS_H

// NO INCLUDES HERE, ON PURPOSE. -include runs before the translation unit's own
// #includes, so pulling in <poll.h> or <sys/socket.h> here put them ahead of
// libsmb2's config.h -- and compat.h then took a different branch and stopped
// declaring asprintf, which broke libsmb2.c. Proven by compiling that file with
// and without this header: 0 errors without, 2 with.
//
// So declare against incomplete types instead. libsmb2 includes <sys/socket.h>
// itself, after config.h, and a pointer to an incomplete struct is all a
// prototype needs.
struct sockaddr;
struct sockaddr_in;
struct sockaddr_in6;
struct pollfd;
struct iovec;
struct timeval;

#ifdef __cplusplus
extern "C" {
#endif

int  tsnx_socket(int domain, int type, int protocol);
int  tsnx_close(int fd);
int  tsnx_connect(int fd, const struct sockaddr *addr, unsigned int len);
int  tsnx_bind(int fd, const struct sockaddr *addr, unsigned int len);
int  tsnx_listen(int fd, int backlog);
int  tsnx_accept(int fd, struct sockaddr *addr, unsigned int *len);
long tsnx_send(int fd, const void *buf, unsigned long n, int flags);
long tsnx_sendto(int fd, const void *buf, unsigned long n, int flags,
                    const struct sockaddr *addr, unsigned int len);
long tsnx_recv(int fd, void *buf, unsigned long n, int flags);
long tsnx_recvfrom(int fd, void *buf, unsigned long n, int flags,
                      struct sockaddr *addr, unsigned int *len);
int  tsnx_poll(struct pollfd *fds, unsigned int n, int timeout);
int  tsnx_shutdown(int fd, int how);
int  tsnx_getsockname(int fd, struct sockaddr *addr, unsigned int *len);
int  tsnx_getpeername(int fd, struct sockaddr *addr, unsigned int *len);
int  tsnx_getsockopt(int fd, int level, int name, void *val, unsigned int *len);
int  tsnx_setsockopt(int fd, int level, int name, const void *val, unsigned int len);
int  tsnx_fcntl(int fd, int cmd, ...);
int  tsnx_ioctl(int fd, int request, ...);
long tsnx_readv(int fd, const struct iovec *iov, int count);
long tsnx_writev(int fd, const struct iovec *iov, int count);

#ifdef __cplusplus
}
#endif

// read/write are deliberately NOT wrapped: compat.h defines them per-platform, and
// a global #define stopped those blocks matching. They cost nothing -- libsmb2 does
// all its I/O through readv/writev (socket.c:281 and :834), which ARE wrapped.
//
// Dropping readv/writev too was a mistake, and it is the reason the tailnet share
// failed with "Error when writing to socket :128". socket() and connect() went
// through the tunnel; writev went to libnx, which has never heard of a tunnel fd.
// errno 128 on WRITE, never on connect -- exactly what the dialog showed.
//
#define socket      tsnx_socket
#define close       tsnx_close
#define connect     tsnx_connect
#define bind        tsnx_bind
#define listen      tsnx_listen
#define accept      tsnx_accept
#define send        tsnx_send
#define sendto      tsnx_sendto
#define recv        tsnx_recv
#define recvfrom    tsnx_recvfrom
#define poll        tsnx_poll
#define shutdown    tsnx_shutdown
#define getsockname tsnx_getsockname
#define getpeername tsnx_getpeername
#define getsockopt  tsnx_getsockopt
#define setsockopt  tsnx_setsockopt
#define fcntl       tsnx_fcntl
#define ioctl       tsnx_ioctl
#define readv       tsnx_readv
#define writev      tsnx_writev

#endif  // CEMU_TSNX_SMB2_SOCKETS_H