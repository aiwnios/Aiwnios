#pragma once
#include <stdint.h>

struct CNetAddr;
struct CInAddr;
struct CNetMux;

/* Normalized cross-platform negative error codes returned by Net* v2 calls
 * and NetLastError(). Values >= 0 always indicate success or byte/event count. */
enum {
  NET_OK = 0,
  NET_ERR = -1,
  NET_EAGAIN = -2,
  NET_EINPROGRESS = -3,
  NET_ECONNRESET = -4,
  NET_EPIPE = -5,
  NET_ETIMEDOUT = -6,
  NET_EADDRINUSE = -7,
  NET_ECONNREFUSED = -8,
  NET_EINVAL = -9,
  NET_EMSGSIZE = -10,
  NET_ENOTCONN = -11,
};

/* Event bitmasks for NetPoll() and NetMux*(). */
enum {
  NET_POLLIN = 1,
  NET_POLLOUT = 2,
  NET_POLLERR = 4,
  NET_POLLHUP = 8,
  NET_POLLNVAL = 16,
};

/* Socket option IDs for NetSetOpt() / NetGetOpt(). */
enum {
  NET_OPT_NODELAY = 1,
  NET_OPT_REUSEADDR = 2,
  NET_OPT_REUSEPORT = 3,
  NET_OPT_KEEPALIVE = 4,
  NET_OPT_NONBLOCK = 5,
  NET_OPT_RCVTIMEO_MS = 6,
  NET_OPT_SNDTIMEO_MS = 7,
  NET_OPT_RCVBUF = 8,
  NET_OPT_SNDBUF = 9,
  NET_OPT_V6ONLY = 10,
  NET_OPT_ERROR = 11,
};

/* Shutdown modes for NetShutdown(). */
enum {
  NET_SHUT_RD = 0,
  NET_SHUT_WR = 1,
  NET_SHUT_RDWR = 2,
};

extern int64_t NetLastError(void);

extern int64_t NetPollForHangup(int64_t argc, int64_t *argv);
extern int64_t NetPollForWrite(int64_t argc, int64_t *argv);
extern int64_t NetPollForRead(int64_t argc, int64_t *argv);
extern int64_t NetPoll(int64_t *fds, int64_t *events, int64_t *revents,
                       int64_t count, int64_t timeout_ms);

extern struct CNetMux *NetMuxNew(void);
extern int64_t NetMuxAdd(struct CNetMux *m, int64_t fd, int64_t events,
                         int64_t udata);
extern int64_t NetMuxMod(struct CNetMux *m, int64_t fd, int64_t events,
                         int64_t udata);
extern int64_t NetMuxDel(struct CNetMux *m, int64_t fd);
extern int64_t NetMuxWait(struct CNetMux *m, int64_t *fds_out,
                          int64_t *events_out, int64_t *udata_out,
                          int64_t max_events, int64_t timeout_ms);
extern void NetMuxFree(struct CNetMux *m);

extern int64_t NetWrite(int64_t s, char *data, int64_t len);
extern int64_t NetRead(int64_t s, char *data, int64_t len);
extern int64_t NetSendVec(int64_t s, char **bufs, int64_t *lens, int64_t count);
extern int64_t NetShutdown(int64_t s, int64_t how);
extern void NetClose(int64_t s);
extern int64_t NetAccept(int64_t socket, struct CNetAddr **addr);
extern int64_t NetAcceptPeer(int64_t socket, struct CInAddr **peer_out);
extern int64_t NetListen(int64_t socket, int64_t max);
extern int64_t NetBindIn(int64_t socket, struct CNetAddr *addr);
extern int64_t NetConnect(int64_t socket, struct CNetAddr *addr);
extern int64_t NetConnectTimeout(int64_t socket, struct CNetAddr *addr,
                                 int64_t timeout_ms);
extern int64_t NetSetOpt(int64_t s, int64_t opt, int64_t val);
extern int64_t NetGetOpt(int64_t s, int64_t opt);
extern struct CInAddr *NetLocalAddr(int64_t s);
extern struct CInAddr *NetPeerAddr(int64_t s);
// ipv is 4 or 6
extern int64_t NetSocketNew(int64_t ipv);
// ipv is 4 or 6
extern struct CNetAddr *NetAddrNew(char *host, int64_t port, int64_t ipv);
extern void NetAddrDel(struct CNetAddr *);

extern int64_t NetUDPSendTo(int64_t s, char *buf, int64_t len,
                            struct CInAddr *to);
extern int64_t NetUDPRecvFrom(int64_t s, char *buf, int64_t len,
                              struct CInAddr **from);
extern int64_t NetUDPSocketNew(int64_t ipv);
extern int64_t NetUDPBind(int64_t s, struct CInAddr *addr);
extern struct CInAddr *NetUDPAddrNew(char *host, int64_t port, int64_t ipv);
extern void NetUDPAddrDel(struct CInAddr *);
extern int64_t NetIP4ByHost(char *host);
