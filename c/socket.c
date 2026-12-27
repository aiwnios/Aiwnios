#ifndef _DEFAULT_SOURCE
#  define _DEFAULT_SOURCE
#endif
#include "aiwn_dsl.h"
#include "aiwn_fs.h"
#include "aiwn_mem.h"
#include "aiwn_sock.h"
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Platform shims (all OS/io_uring/mux #ifdefs hoisted here) ----------- */
#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0603
#  endif
#  include <winsock2.h>
#  include <windows.h>
#  include <iphlpapi.h>
#  include <ws2tcpip.h>
typedef WSAPOLLFD aiwn_pollfd;
typedef SOCKET aiwn_sock_t;
typedef WSABUF aiwn_iov;
#  define NET_SHUT_MAP(h)                                                      \
    ((h) == NET_SHUT_RD ? SD_RECEIVE : (h) == NET_SHUT_WR ? SD_SEND : SD_BOTH)
#  define aiwn_sys_errno() WSAGetLastError()
static inline void net_init(void) {
  static int64_t done;
  static WSADATA ws;
  if (!done) { WSAStartup(MAKEWORD(2, 2), &ws); done = 1; }
}
static inline void aiwn_sys_close(int64_t s) {
  shutdown((SOCKET)s, SD_BOTH);
  closesocket((SOCKET)s);
}
static inline int aiwn_sys_poll(aiwn_pollfd *pf, int64_t n, int to) {
  return WSAPoll(pf, (ULONG)n, to);
}
static inline void apply_default_sock_flags(int64_t s) { (void)s; }
static inline int64_t aiwn_sys_nonblock_get(int64_t s) { (void)s; return 0; }
static inline int aiwn_sys_nonblock_set(int64_t s, int64_t v) {
  u_long mode = v ? 1 : 0;
  return ioctlsocket((SOCKET)s, FIONBIO, &mode);
}
static inline int aiwn_sys_timeo_set(int64_t s, int so, int64_t ms) {
  DWORD d = (DWORD)ms;
  return setsockopt((SOCKET)s, SOL_SOCKET, so, (const char *)&d, sizeof d);
}
#else /* POSIX */
#  include <arpa/inet.h>
#  include <fcntl.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <poll.h>
#  include <signal.h>
#  include <sys/socket.h>
#  include <sys/time.h>
#  include <sys/types.h>
#  include <sys/uio.h>
#  include <unistd.h>
#  if defined(__linux__) && !defined(__EMSCRIPTEN__)
#    include <sys/epoll.h>
#    define AIWN_MUX_EPOLL 1
#  elif (defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
         defined(__NetBSD__)) && !defined(__EMSCRIPTEN__)
#    include <sys/event.h>
#    define AIWN_MUX_KQUEUE 1
#  endif
#  if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
#    include <linux/io_uring.h>
#    define AIWN_RING_SOCK 1
#  else
#    define AIWN_RING_SOCK 0
#  endif
typedef struct pollfd aiwn_pollfd;
typedef int aiwn_sock_t;
typedef struct iovec aiwn_iov;
#  define NET_SHUT_MAP(h)                                                      \
    ((h) == NET_SHUT_RD ? SHUT_RD : (h) == NET_SHUT_WR ? SHUT_WR : SHUT_RDWR)
#  define aiwn_sys_errno() errno
static inline void net_init(void) {
  // Ignore SIGPIPE once so closed peer sockets return EPIPE instead of killing the process.
  static int done;
  if (!done) { signal(SIGPIPE, SIG_IGN); done = 1; }
}
static inline void aiwn_sys_close(int64_t s) {
  shutdown((int)s, SHUT_RDWR);
  close((int)s);
}
static inline int aiwn_sys_poll(aiwn_pollfd *pf, int64_t n, int to) {
  int r;
  do { r = poll(pf, (nfds_t)n, to); } while (r < 0 && errno == EINTR);
  return r;
}
static inline void apply_default_sock_flags(int64_t s) {
  int fl = fcntl((int)s, F_GETFD, 0);
  if (fl >= 0) fcntl((int)s, F_SETFD, fl | FD_CLOEXEC);
#  ifdef SO_NOSIGPIPE
  int nosig = 1;
  setsockopt((int)s, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof nosig);
#  endif
#  if defined(__FreeBSD__) || defined(__linux__) || defined(__APPLE__) || \
      defined(__OpenBSD__) || defined(__NetBSD__)
  int yes = 1;
  setsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
#  endif
}
static inline int64_t aiwn_sys_nonblock_get(int64_t s) {
  int fl = fcntl((int)s, F_GETFL, 0);
  return fl < 0 ? -1 : ((fl & O_NONBLOCK) ? 1 : 0);
}
static inline int aiwn_sys_nonblock_set(int64_t s, int64_t v) {
  int fl = fcntl((int)s, F_GETFL, 0);
  P(fl < 0, -1);
  return fcntl((int)s, F_SETFL, v ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
}
static inline int aiwn_sys_timeo_set(int64_t s, int so, int64_t ms) {
  struct timeval tv = {.tv_sec = (time_t)(ms / 1000),
                       .tv_usec = (suseconds_t)((ms % 1000) * 1000)};
  return setsockopt((int)s, SOL_SOCKET, so, &tv, sizeof tv);
}
#endif

#ifndef MSG_NOSIGNAL
#  define MSG_NOSIGNAL 0
#endif

/* ---- Error state & mapping ----------------------------------------------- */
static _Thread_local int64_t tls_last_net_err = NET_OK;

static int64_t map_sys_err(int err) {
  P(err == 0, NET_OK);
#ifdef _WIN32
  SW(err) {
  case WSAEWOULDBLOCK:  return NET_EAGAIN;
  case WSAEINPROGRESS:
  case WSAEALREADY:     return NET_EINPROGRESS;
  case WSAECONNRESET:
  case WSAECONNABORTED: return NET_ECONNRESET;
  case WSAESHUTDOWN:    return NET_EPIPE;
  case WSAETIMEDOUT:    return NET_ETIMEDOUT;
  case WSAEADDRINUSE:   return NET_EADDRINUSE;
  case WSAECONNREFUSED: return NET_ECONNREFUSED;
  case WSAEINVAL:       return NET_EINVAL;
  case WSAEMSGSIZE:     return NET_EMSGSIZE;
  case WSAENOTCONN:     return NET_ENOTCONN;
  default:              return NET_ERR;
  }
#else
  SW(err) {
  case EAGAIN:
#  if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
  case EWOULDBLOCK:
#  endif
    return NET_EAGAIN;
  case EINPROGRESS:
  case EALREADY:     return NET_EINPROGRESS;
  case ECONNRESET:
  case ECONNABORTED: return NET_ECONNRESET;
  case EPIPE:        return NET_EPIPE;
  case ETIMEDOUT:    return NET_ETIMEDOUT;
  case EADDRINUSE:   return NET_EADDRINUSE;
  case ECONNREFUSED: return NET_ECONNREFUSED;
  case EINVAL:       return NET_EINVAL;
  case EMSGSIZE:     return NET_EMSGSIZE;
  case ENOTCONN:     return NET_ENOTCONN;
  default:           return NET_ERR;
  }
#endif
}

static inline int64_t record_err_code(int64_t code) { return (tls_last_net_err = code); }
static inline int64_t record_sys_err(void) { return record_err_code(map_sys_err(aiwn_sys_errno())); }
static inline int64_t net_ok_val(int64_t v) { tls_last_net_err = NET_OK; return v; }
static inline int64_t net_finish(int64_t r) { return r < 0 ? record_sys_err() : net_ok_val(r); }
static inline int64_t net_ring_done(int res, int ok_is_zero) {
  return res < 0 ? record_err_code(map_sys_err(-res)) : net_ok_val(ok_is_zero ? NET_OK : res);
}
static inline int clamp_timeout(int64_t ms) {
  return ms < 0 ? -1 : (ms > INT_MAX ? INT_MAX : (int)ms);
}
int64_t NetLastError(void) { return tls_last_net_err; }

/* ---- Optional io_uring socket helpers ------------------------------------ */
#if defined(AIWN_RING_SOCK) && AIWN_RING_SOCK
static int ring_one_op(const struct io_uring_sqe *op, int *out) {
  struct io_uring_sqe copy = *op;
  return AiwnRingOne(&copy, out);
}
static int ring_socket_new(int fam, int type, int proto, int *out) {
#  ifdef IORING_SETUP_SINGLE_ISSUER
  struct io_uring_sqe op = {.opcode = IORING_OP_SOCKET, .fd = fam, .off = type, .len = proto};
  return AiwnRingOne(&op, out);
#  endif
  (void)fam; (void)type; (void)proto; (void)out;
  return 0;
}
static int ring_stream_io(int fd, char *data, int64_t len, int send_dir, int *out) {
  P(!len, 0);
  struct io_uring_sqe op = {.opcode = send_dir ? IORING_OP_SEND : IORING_OP_RECV,
                            .fd = fd, .addr = (uintptr_t)data,
                            .len = len > INT32_MAX ? INT32_MAX : (unsigned)len,
                            .msg_flags = send_dir ? MSG_NOSIGNAL : 0};
  return AiwnRingOne(&op, out);
}
static int ring_shutdown(int fd, int sh, int *out) {
#  ifdef IORING_SETUP_SINGLE_ISSUER
  struct io_uring_sqe op = {.opcode = IORING_OP_SHUTDOWN, .fd = fd, .len = (unsigned)sh};
  return AiwnRingOne(&op, out);
#  endif
  (void)fd; (void)sh; (void)out;
  return 0;
}
static int ring_close(int fd) {
#  ifdef IORING_FEAT_EXT_ARG
  // Even ENOTCONN on a listening or unconnected socket must not leak the fd.
  struct io_uring_sqe ops[2] = {
      {.opcode = IORING_OP_SHUTDOWN, .fd = fd, .len = SHUT_RDWR, .flags = IOSQE_IO_HARDLINK},
      {.opcode = IORING_OP_CLOSE, .fd = fd}};
  int res[2];
  if (AiwnRingRun(ops, 2, res)) {
    if (res[1] == -ECANCELED) close(fd);
    return 1;
  }
#  endif
  (void)fd;
  return 0;
}
#else
static inline int ring_socket_new(int f, int t, int p, int *o) { (void)f;(void)t;(void)p;(void)o; return 0; }
static inline int ring_stream_io(int fd, char *d, int64_t l, int w, int *o) { (void)fd;(void)d;(void)l;(void)w;(void)o; return 0; }
static inline int ring_shutdown(int fd, int sh, int *o) { (void)fd;(void)sh;(void)o; return 0; }
static inline int ring_close(int fd) { (void)fd; return 0; }
#endif

/* ---- Address types & helpers --------------------------------------------- */
/* address/port stay first (HolyC reads them); the socket address is large
 * enough for IPv6, and len is the size actually filled in. */
typedef struct CInAddr {
  char *address;
  int64_t port;
  union {
    struct sockaddr sa;
    struct sockaddr_in in4;
    struct sockaddr_in6 in6;
    struct sockaddr_storage ss;
  } u;
  socklen_t len;
} CInAddr;

typedef struct CNetAddr { struct addrinfo *ai; } CNetAddr;

static void in_addr_describe(CInAddr *a) {
  char text[INET6_ADDRSTRLEN] = "";
  if (a->u.sa.sa_family == AF_INET6) {
    inet_ntop(AF_INET6, &a->u.in6.sin6_addr, text, sizeof text);
    a->port = ntohs(a->u.in6.sin6_port);
  } else if (a->u.sa.sa_family == AF_INET) {
    inet_ntop(AF_INET, &a->u.in4.sin_addr, text, sizeof text);
    a->port = ntohs(a->u.in4.sin_port);
  }
  a->address = A_STRDUP(text, NULL);
}

static CInAddr *in_addr_clone(CInAddr *tmp, socklen_t alen) {
  tmp->len = AIWN_MIN(alen, (socklen_t)sizeof(tmp->u));
  in_addr_describe(tmp);
  CInAddr *ret = A_CALLOC(sizeof *ret, NULL);
  if (ret) *ret = *tmp;
  else A_FREE(tmp->address);
  return ret;
}

static int64_t net_open_sock(int64_t ipv, int type, int proto) {
  net_init();
  int fam = ipv == 4 ? AF_INET : ipv == 6 ? AF_INET6 : -1;
  P(fam < 0, record_err_code(NET_EINVAL));
  int64_t s;
  int rres;
  if (ring_socket_new(fam, type, proto, &rres)) {
    P(rres < 0, record_err_code(map_sys_err(-rres)));
    s = rres;
  } else {
#ifdef _WIN32
    SOCKET ws = socket(fam, type, proto);
    s = ws == INVALID_SOCKET ? -1 : (int64_t)ws;
#else
    s = socket(fam, type, proto);
#endif
    P(s < 0, record_sys_err());
  }
  apply_default_sock_flags(s);
  return net_ok_val(s);
}

/* ---- TCP & Core Socket API ----------------------------------------------- */
int64_t NetIP4ByHost(char *host) {
  CNetAddr *addr = NetAddrNew(host, 0, 4);
  P(!addr || !addr->ai, 0);
  /* Read s_addr directly instead of non-reentrant inet_ntoa/inet_addr. */
  uint32_t ip = ((const struct sockaddr_in *)addr->ai->ai_addr)->sin_addr.s_addr;
  NetAddrDel(addr);
  return (int64_t)ip;
}

int64_t NetSocketNew(int64_t ipv) { return net_open_sock(ipv, SOCK_STREAM, IPPROTO_TCP); }

CNetAddr *NetAddrNew(char *host, int64_t port, int64_t ipv) {
  net_init();
  int fam = ipv == 4 ? AF_INET : ipv == 6 ? AF_INET6 : AF_UNSPEC;
  P(!AIWN_BETWEEN(port, 0, 65535), (record_err_code(NET_EINVAL), (CNetAddr *)NULL));
  CNetAddr *ret = A_CALLOC(sizeof *ret, NULL);
  P(!ret, NULL);
  char buf[32];
  struct addrinfo hints = {.ai_family = fam, .ai_socktype = SOCK_STREAM, .ai_flags = AI_PASSIVE};
  snprintf(buf, sizeof buf, "%lld", (long long)port);
  if (getaddrinfo(host, buf, &hints, &ret->ai) != 0) {
    record_err_code(NET_ERR);
    A_FREE(ret);
    return NULL;
  }
  return (CNetAddr *)(uintptr_t)(net_ok_val((int64_t)(uintptr_t)ret));
}

void NetAddrDel(CNetAddr *addr) {
  PV(!addr);
  if (addr->ai) freeaddrinfo(addr->ai);
  A_FREE(addr);
}

int64_t NetConnect(int64_t s, CNetAddr *address) {
  P(!address || !address->ai, record_err_code(NET_EINVAL));
#if defined(AIWN_RING_SOCK) && AIWN_RING_SOCK
  struct io_uring_sqe op = {.opcode = IORING_OP_CONNECT, .fd = (int)s,
                            .addr = (uintptr_t)address->ai->ai_addr,
                            .off = address->ai->ai_addrlen};
  int res;
  if (ring_one_op(&op, &res)) return net_ring_done(res, 1);
#endif
  P(connect((int)s, address->ai->ai_addr, address->ai->ai_addrlen) < 0, record_sys_err());
  return net_ok_val(NET_OK);
}

int64_t NetConnectTimeout(int64_t s, CNetAddr *address, int64_t timeout_ms) {
  P(!address || !address->ai, record_err_code(NET_EINVAL));
  P(timeout_ms <= 0, NetConnect(s, address));
  int64_t was_nb = NetGetOpt(s, NET_OPT_NONBLOCK);
  if (was_nb < 0) was_nb = 0;
  if (!was_nb) NetSetOpt(s, NET_OPT_NONBLOCK, 1);
  int64_t rc = NetConnect(s, address);
  if (rc == NET_EINPROGRESS || rc == NET_EAGAIN) {
    int64_t fd = s, ev = NET_POLLOUT, rev = 0;
    int64_t pr = NetPoll(&fd, &ev, &rev, 1, timeout_ms);
    if (pr == 0) rc = record_err_code(NET_ETIMEDOUT);
    else if (pr < 0) rc = NetLastError();
    else {
      int64_t so_err = NetGetOpt(s, NET_OPT_ERROR);
      rc = so_err == 0 ? NET_OK : record_err_code(map_sys_err((int)so_err));
    }
  }
  if (!was_nb) NetSetOpt(s, NET_OPT_NONBLOCK, 0);
  if (rc == NET_OK) tls_last_net_err = NET_OK;
  return rc;
}

int64_t NetBindIn(int64_t s, CNetAddr *address) {
  P(!address || !address->ai, record_err_code(NET_EINVAL));
  P(bind((int)s, address->ai->ai_addr, address->ai->ai_addrlen) < 0, record_sys_err());
  return net_ok_val(NET_OK);
}

int64_t NetListen(int64_t s, int64_t max) {
  int backlog = (max <= 0 || max > INT_MAX) ? 128 : (int)max;
  P(listen((int)s, backlog) < 0, record_sys_err());
  return net_ok_val(NET_OK);
}

int64_t NetAcceptPeer(int64_t s, CInAddr **peer_out) {
  if (peer_out) *peer_out = NULL;
  CInAddr tmp = {0};
  socklen_t alen = sizeof tmp.u;
  int64_t con = -1;
#if defined(AIWN_RING_SOCK) && AIWN_RING_SOCK
  struct io_uring_sqe op = {.opcode = IORING_OP_ACCEPT, .fd = (int)s,
                            .addr = peer_out ? (uintptr_t)&tmp.u.sa : 0,
                            .addr2 = peer_out ? (uintptr_t)&alen : 0};
  int c;
  if (ring_one_op(&op, &c)) {
    P(c < 0, record_err_code(map_sys_err(-c)));
    con = c;
  } else
#endif
  {
#ifdef _WIN32
    SOCKET ws = accept((SOCKET)s, peer_out ? &tmp.u.sa : NULL, peer_out ? &alen : NULL);
    con = ws == INVALID_SOCKET ? -1 : (int64_t)ws;
#else
    con = accept((int)s, peer_out ? &tmp.u.sa : NULL, peer_out ? &alen : NULL);
#endif
    P(con < 0, record_sys_err());
  }
  apply_default_sock_flags(con);
  if (peer_out) *peer_out = in_addr_clone(&tmp, alen);
  return net_ok_val(con);
}

int64_t NetAccept(int64_t s, CNetAddr **addr) {
  if (addr) *addr = NULL;
  return NetAcceptPeer(s, NULL);
}

int64_t NetShutdown(int64_t s, int64_t how) {
  int sh = NET_SHUT_MAP(how), res;
  if (ring_shutdown((int)s, sh, &res)) return net_ring_done(res, 1);
  P(shutdown((aiwn_sock_t)s, sh) != 0, record_sys_err());
  return net_ok_val(NET_OK);
}

void NetClose(int64_t s) {
  PV(s < 0);
  if (!ring_close((int)s)) aiwn_sys_close(s);
}

static int64_t net_stream_io(int64_t s, char *data, int64_t len, int is_write) {
  P(len < 0 || !data, record_err_code(NET_ERR));
  P(len == 0, 0);
  int rres;
  if (ring_stream_io((int)s, data, len, is_write, &rres)) return net_ring_done(rres, 0);
#ifdef _WIN32
  int n = (int)AIWN_MIN(len, (int64_t)INT_MAX);
  return net_finish(is_write ? send((SOCKET)s, data, n, 0) : recv((SOCKET)s, data, n, 0));
#else
  return net_finish(is_write ? send((int)s, data, (size_t)len, MSG_NOSIGNAL)
                             : recv((int)s, data, (size_t)len, 0));
#endif
}

int64_t NetWrite(int64_t s, char *data, int64_t len) { return net_stream_io(s, data, len, 1); }
int64_t NetRead(int64_t s, char *data, int64_t len)  { return net_stream_io(s, data, len, 0); }

int64_t NetSendVec(int64_t s, char **bufs, int64_t *lens, int64_t count) {
  P(!bufs || !lens || count <= 0, record_err_code(NET_EINVAL));
  enum { VEC_STACK = 16 };
  count = AIWN_MIN(count, (int64_t)1024);
  aiwn_iov stack_v[VEC_STACK];
  aiwn_iov *v = count <= VEC_STACK ? stack_v : malloc((size_t)count * sizeof *v);
  P(!v, record_err_code(NET_ERR));
  size_t n = 0;
  DOi(i, count, {
    if (lens[i] < 0 || (!bufs[i] && lens[i] > 0)) {
      aiwn_free_if_heap(v, stack_v);
      return record_err_code(NET_EINVAL);
    }
    if (lens[i] == 0) continue;
#ifdef _WIN32
    v[n].buf = bufs[i];
    v[n].len = (ULONG)AIWN_MIN(lens[i], (int64_t)ULONG_MAX);
#else
    v[n] = (struct iovec){.iov_base = bufs[i], .iov_len = (size_t)lens[i]};
#endif
    n++;
  });
  if (!n) { aiwn_free_if_heap(v, stack_v); return 0; }
#ifdef _WIN32
  DWORD sent = 0;
  int rc = WSASend((SOCKET)s, v, (DWORD)n, &sent, 0, NULL, NULL);
  aiwn_free_if_heap(v, stack_v);
  P(rc != 0, record_sys_err());
  return net_ok_val((int64_t)sent);
#else
  struct msghdr msg = {.msg_iov = v, .msg_iovlen = (int)n};
#  if defined(AIWN_RING_SOCK) && AIWN_RING_SOCK
  struct io_uring_sqe op = {.opcode = IORING_OP_SENDMSG, .fd = (int)s,
                            .addr = (uintptr_t)&msg, .msg_flags = MSG_NOSIGNAL};
  int res;
  if (ring_one_op(&op, &res)) {
    aiwn_free_if_heap(v, stack_v);
    return net_ring_done(res, 0);
  }
#  endif
  ssize_t r = sendmsg((int)s, &msg, MSG_NOSIGNAL);
  aiwn_free_if_heap(v, stack_v);
  return net_finish((int64_t)r);
#endif
}

/* ---- Socket options & peer addresses ------------------------------------- */
static int64_t net_sockopt_int(int64_t s, int level, int name, int val, int is_set) {
  int v = val;
  socklen_t len = sizeof v;
  int rc = is_set ? setsockopt((aiwn_sock_t)s, level, name, (const char *)&v, len)
                  : getsockopt((aiwn_sock_t)s, level, name, (char *)&v, &len);
  P(rc != 0, record_sys_err());
  return net_ok_val(is_set ? NET_OK : v);
}

static int net_opt_level_name(int64_t opt, int *lvl, int *name, int is_set) {
  SW(opt) {
  CS(NET_OPT_NODELAY,   *lvl = IPPROTO_TCP; *name = TCP_NODELAY;  return 1);
  CS(NET_OPT_REUSEADDR, *lvl = SOL_SOCKET;  *name = SO_REUSEADDR; return 1);
  CS(NET_OPT_KEEPALIVE, *lvl = SOL_SOCKET;  *name = SO_KEEPALIVE; return 1);
  CS(NET_OPT_RCVBUF,    *lvl = SOL_SOCKET;  *name = SO_RCVBUF;    return 1);
  CS(NET_OPT_SNDBUF,    *lvl = SOL_SOCKET;  *name = SO_SNDBUF;    return 1);
  CS(NET_OPT_ERROR,     P(is_set, 0); *lvl = SOL_SOCKET; *name = SO_ERROR; return 1);
  CD return 0;
  }
}

int64_t NetSetOpt(int64_t s, int64_t opt, int64_t val) {
  int lvl, name, rc = 0;
  if (net_opt_level_name(opt, &lvl, &name, 1))
    return net_sockopt_int(s, lvl, name, (int)val, 1);
  SW(opt) {
  CS(NET_OPT_REUSEPORT,
#if defined(SO_REUSEPORT) && !defined(_WIN32)
     return net_sockopt_int(s, SOL_SOCKET, SO_REUSEPORT, (int)val, 1);
#else
     return net_ok_val(NET_OK);
#endif
  );
  CS(NET_OPT_V6ONLY,
#ifdef IPV6_V6ONLY
     return net_sockopt_int(s, IPPROTO_IPV6, IPV6_V6ONLY, (int)val, 1);
#else
     return net_ok_val(NET_OK);
#endif
  );
  CS(NET_OPT_NONBLOCK, rc = aiwn_sys_nonblock_set(s, val));
  case NET_OPT_RCVTIMEO_MS:
  case NET_OPT_SNDTIMEO_MS:
    rc = aiwn_sys_timeo_set(s, opt == NET_OPT_RCVTIMEO_MS ? SO_RCVTIMEO : SO_SNDTIMEO,
                            AIWN_MAX(val, (int64_t)0));
    break;
  CD return record_err_code(NET_EINVAL);
  }
  P(rc != 0, record_sys_err());
  return net_ok_val(NET_OK);
}

int64_t NetGetOpt(int64_t s, int64_t opt) {
  int lvl, name;
  if (net_opt_level_name(opt, &lvl, &name, 0))
    return net_sockopt_int(s, lvl, name, 0, 0);
  if (opt == NET_OPT_NONBLOCK) {
    int64_t r = aiwn_sys_nonblock_get(s);
    return r < 0 ? record_sys_err() : r;
  }
  return record_err_code(NET_EINVAL);
}

static CInAddr *query_sock_addr(int64_t s, bool peer) {
  CInAddr tmp = {0};
  socklen_t alen = sizeof tmp.u;
  int rc = peer ? getpeername((aiwn_sock_t)s, &tmp.u.sa, &alen)
                : getsockname((aiwn_sock_t)s, &tmp.u.sa, &alen);
  P(rc != 0, (record_sys_err(), (CInAddr *)NULL));
  CInAddr *ret = in_addr_clone(&tmp, alen);
  if (ret) tls_last_net_err = NET_OK;
  return ret;
}

CInAddr *NetLocalAddr(int64_t s) { return query_sock_addr(s, false); }
CInAddr *NetPeerAddr(int64_t s)  { return query_sock_addr(s, true); }

/* ---- Polling ------------------------------------------------------------- */
static inline short net_ev_to_poll(int64_t ev) {
  return ((ev & NET_POLLIN) ? POLLIN : 0) | ((ev & NET_POLLOUT) ? POLLOUT : 0);
}
static inline int64_t poll_to_net_ev(short re) {
  return ((re & POLLIN) ? NET_POLLIN : 0) | ((re & POLLOUT) ? NET_POLLOUT : 0) |
         ((re & POLLERR) ? NET_POLLERR : 0) | ((re & POLLHUP) ? NET_POLLHUP : 0) |
         ((re & POLLNVAL) ? NET_POLLNVAL : 0);
}

int64_t NetPoll(int64_t *fds, int64_t *events, int64_t *revents,
                int64_t count, int64_t timeout_ms) {
  P(count <= 0 || !fds || !events || !revents, record_err_code(NET_EINVAL));
  enum { POLL_STACK = 64 };
  aiwn_pollfd stack_p[POLL_STACK];
  aiwn_pollfd *pf = count <= POLL_STACK ? stack_p : malloc((size_t)count * sizeof *pf);
  P(!pf, record_err_code(NET_ERR));
  DOi(i, count, pf[i] = (aiwn_pollfd){.fd = (aiwn_sock_t)fds[i], .events = net_ev_to_poll(events[i])});
  int r = aiwn_sys_poll(pf, count, clamp_timeout(timeout_ms));
  if (r >= 0) DOi(i, count, revents[i] = poll_to_net_ev(pf[i].revents));
  aiwn_free_if_heap(pf, stack_p);
  return net_finish(r);
}

static int64_t _PollFor(int64_t _for, int64_t argc, int64_t *argv) {
  P(argc <= 0 || !argv, -1);
  enum { POLL_STACK = 64 };
  aiwn_pollfd stack_p[POLL_STACK];
  aiwn_pollfd *pf = argc <= POLL_STACK ? stack_p : malloc((size_t)argc * sizeof *pf);
  P(!pf, -1);
  DOi(i, argc, pf[i] = (aiwn_pollfd){.fd = (aiwn_sock_t)argv[i], .events = (short)_for});
  aiwn_sys_poll(pf, argc, 0);
  int64_t found = -1;
  DOi(i, argc, {
    if ((pf[i].revents & POLLHUP) && !(_for & POLLHUP)) continue;
    if (pf[i].revents & _for) { found = i; break; }
  });
  aiwn_free_if_heap(pf, stack_p);
  return found;
}
int64_t NetPollForRead(int64_t argc, int64_t *argv)   { return _PollFor(POLLIN, argc, argv); }
int64_t NetPollForWrite(int64_t argc, int64_t *argv)  { return _PollFor(POLLOUT, argc, argv); }
int64_t NetPollForHangup(int64_t argc, int64_t *argv) { return _PollFor(POLLHUP, argc, argv); }

/* ---- Scalable Event Multiplexer (epoll / kqueue / poll fallback) --------- */
typedef struct NetMuxEntry { int64_t fd, events, udata; } NetMuxEntry;
typedef struct CNetMux {
#if defined(AIWN_MUX_EPOLL) || defined(AIWN_MUX_KQUEUE)
  int kfd;
#endif
  NetMuxEntry *entries;
  size_t count, cap;
} CNetMux;

static int mux_find(const CNetMux *m, int64_t fd) {
  DOi(i, m->count, P(m->entries[i].fd == fd, (int)i));
  return -1;
}

static int mux_upsert(CNetMux *m, int64_t fd, int64_t events, int64_t udata) {
  int idx = mux_find(m, fd);
  if (idx >= 0) {
    m->entries[idx].events = events;
    m->entries[idx].udata = udata;
    return idx;
  }
  AIWN_VEC_GROW_MIN(m->entries, m->cap, m->count + 1, (size_t)64, return -1);
  m->entries[m->count] = (NetMuxEntry){fd, events, udata};
  return (int)(m->count++);
}

CNetMux *NetMuxNew(void) {
  CNetMux *m = calloc(1, sizeof *m);
  P(!m, NULL);
#if defined(AIWN_MUX_EPOLL)
  m->kfd = epoll_create1(EPOLL_CLOEXEC);
  if (m->kfd < 0) { record_sys_err(); free(m); return NULL; }
#elif defined(AIWN_MUX_KQUEUE)
  m->kfd = kqueue();
  if (m->kfd < 0) { record_sys_err(); free(m); return NULL; }
  fcntl(m->kfd, F_SETFD, FD_CLOEXEC);
#endif
  tls_last_net_err = NET_OK;
  return m;
}

static int64_t mux_set(CNetMux *m, int64_t fd, int64_t events, int64_t udata, int is_add) {
  P(!m || fd < 0, record_err_code(NET_EINVAL));
  P(mux_upsert(m, fd, events, udata) < 0, record_err_code(NET_ERR));
#if defined(AIWN_MUX_EPOLL)
  struct epoll_event ev = {
      .events = ((events & NET_POLLIN) ? EPOLLIN : 0) | ((events & NET_POLLOUT) ? EPOLLOUT : 0),
      .data.fd = (int)fd};
  int op = is_add ? EPOLL_CTL_ADD : EPOLL_CTL_MOD;
  if (epoll_ctl(m->kfd, op, (int)fd, &ev) < 0 &&
      !(is_add && errno == EEXIST && epoll_ctl(m->kfd, EPOLL_CTL_MOD, (int)fd, &ev) == 0))
    return record_sys_err();
#elif defined(AIWN_MUX_KQUEUE)
  struct kevent kev[2];
  EV_SET(&kev[0], (uintptr_t)fd, EVFILT_READ,
         (events & NET_POLLIN) ? (EV_ADD | EV_ENABLE) : (EV_ADD | EV_DISABLE), 0, 0, (void *)(intptr_t)udata);
  EV_SET(&kev[1], (uintptr_t)fd, EVFILT_WRITE,
         (events & NET_POLLOUT) ? (EV_ADD | EV_ENABLE) : (EV_ADD | EV_DISABLE), 0, 0, (void *)(intptr_t)udata);
  P(kevent(m->kfd, kev, 2, NULL, 0, NULL) < 0, record_sys_err());
#else
  (void)is_add;
#endif
  return net_ok_val(NET_OK);
}

int64_t NetMuxAdd(CNetMux *m, int64_t fd, int64_t ev, int64_t ud) { return mux_set(m, fd, ev, ud, 1); }
int64_t NetMuxMod(CNetMux *m, int64_t fd, int64_t ev, int64_t ud) { return mux_set(m, fd, ev, ud, 0); }

int64_t NetMuxDel(CNetMux *m, int64_t fd) {
  P(!m || fd < 0, record_err_code(NET_EINVAL));
  int idx = mux_find(m, fd);
  if (idx >= 0) m->entries[idx] = m->entries[--m->count];
#if defined(AIWN_MUX_EPOLL)
  epoll_ctl(m->kfd, EPOLL_CTL_DEL, (int)fd, NULL);
#elif defined(AIWN_MUX_KQUEUE)
  struct kevent kev[2];
  EV_SET(&kev[0], (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
  EV_SET(&kev[1], (uintptr_t)fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
  kevent(m->kfd, kev, 2, NULL, 0, NULL);
#endif
  return net_ok_val(NET_OK);
}

int64_t NetMuxWait(CNetMux *m, int64_t *fds_out, int64_t *events_out,
                   int64_t *udata_out, int64_t max_events, int64_t timeout_ms) {
  P(!m || !fds_out || !events_out || max_events <= 0, record_err_code(NET_EINVAL));
  int cap = (int)AIWN_MIN(max_events, (int64_t)256);
  int to = clamp_timeout(timeout_ms);
#if defined(AIWN_MUX_EPOLL)
  struct epoll_event evs[256];
  int n;
  do { n = epoll_wait(m->kfd, evs, cap, to); } while (n < 0 && errno == EINTR);
  P(n < 0, record_sys_err());
  DOi(i, n, {
    int64_t fd = evs[i].data.fd;
    fds_out[i] = fd;
    events_out[i] = ((evs[i].events & EPOLLIN) ? NET_POLLIN : 0) |
                    ((evs[i].events & EPOLLOUT) ? NET_POLLOUT : 0) |
                    ((evs[i].events & EPOLLERR) ? NET_POLLERR : 0) |
                    ((evs[i].events & EPOLLHUP) ? NET_POLLHUP : 0);
    if (udata_out) {
      int idx = mux_find(m, fd);
      udata_out[i] = idx >= 0 ? m->entries[idx].udata : 0;
    }
  });
  return net_ok_val(n);
#elif defined(AIWN_MUX_KQUEUE)
  struct kevent evs[256];
  struct timespec ts = {.tv_sec = to / 1000, .tv_nsec = (long)(to % 1000) * 1000000L};
  int n;
  do { n = kevent(m->kfd, NULL, 0, evs, cap, to >= 0 ? &ts : NULL); } while (n < 0 && errno == EINTR);
  P(n < 0, record_sys_err());
  DOi(i, n, {
    fds_out[i] = (int64_t)evs[i].ident;
    events_out[i] = ((evs[i].filter == EVFILT_READ) ? NET_POLLIN : 0) |
                    ((evs[i].filter == EVFILT_WRITE) ? NET_POLLOUT : 0) |
                    ((evs[i].flags & EV_EOF) ? NET_POLLHUP : 0) |
                    ((evs[i].flags & EV_ERROR) ? NET_POLLERR : 0);
    if (udata_out) udata_out[i] = (int64_t)(intptr_t)evs[i].udata;
  });
  return net_ok_val(n);
#else
  (void)to;
  P(m->count == 0, 0);
  size_t cnt = m->count;
  AIWN_AUTO_FREE int64_t *pfds = malloc(cnt * sizeof *pfds);
  AIWN_AUTO_FREE int64_t *pevs = malloc(cnt * sizeof *pevs);
  AIWN_AUTO_FREE int64_t *prev = calloc(cnt, sizeof *prev);
  P(!pfds || !pevs || !prev, record_err_code(NET_ERR));
  DOi(i, cnt, pfds[i] = m->entries[i].fd; pevs[i] = m->entries[i].events);
  int64_t r = NetPoll(pfds, pevs, prev, (int64_t)cnt, timeout_ms);
  int64_t out_n = 0;
  if (r > 0)
    DOi(i, cnt, {
      if (out_n >= cap) break;
      if (!prev[i]) continue;
      fds_out[out_n] = pfds[i];
      events_out[out_n] = prev[i];
      if (udata_out) udata_out[out_n] = m->entries[i].udata;
      out_n++;
    });
  return r < 0 ? r : out_n;
#endif
}

void NetMuxFree(CNetMux *m) {
  PV(!m);
#if defined(AIWN_MUX_EPOLL) || defined(AIWN_MUX_KQUEUE)
  if (m->kfd >= 0) close(m->kfd);
#endif
  free(m->entries);
  free(m);
}

/* ---- UDP API ------------------------------------------------------------- */
int64_t NetUDPSocketNew(int64_t ipv) {
  int64_t s = net_open_sock(ipv, SOCK_DGRAM, 0);
  P(s < 0, s);
#ifdef _WIN32
  aiwn_sys_nonblock_set(s, 1);
#elif defined(__FreeBSD__) || defined(__linux__) || defined(__APPLE__) || \
      defined(__OpenBSD__) || defined(__NetBSD__)
  struct timeval rt = {0, 3000};
  setsockopt((int)s, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof rt);
#endif
  return net_ok_val(s);
}

int64_t NetUDPBind(int64_t s, CInAddr *addr) {
  P(!addr || !addr->len, record_err_code(NET_EINVAL));
  P(bind((aiwn_sock_t)s, &addr->u.sa, addr->len) < 0, record_sys_err());
  return net_ok_val(NET_OK);
}

int64_t NetUDPRecvFrom(int64_t s, char *buf, int64_t len, CInAddr **from) {
  P(len < 0 || !buf, record_err_code(NET_ERR));
  if (from) *from = NULL;
  CInAddr tmp = {0};
  socklen_t alen = sizeof tmp.u;
  int64_t r = recvfrom((aiwn_sock_t)s, buf, (size_t)len, 0, &tmp.u.sa, &alen);
  P(r < 0, record_sys_err());
  if (from) *from = in_addr_clone(&tmp, alen);
  return net_ok_val(r);
}

CInAddr *NetUDPAddrNew(char *host, int64_t port, int64_t ipv) {
  net_init();
  int fam = ipv == 4 ? AF_INET : ipv == 6 ? AF_INET6 : -1;
  P(fam < 0 || !host || !AIWN_BETWEEN(port, 0, 65535),
    (record_err_code(NET_EINVAL), (CInAddr *)NULL));
  struct addrinfo hints = {.ai_family = fam, .ai_socktype = SOCK_DGRAM}, *res = NULL;
  P(getaddrinfo(host, NULL, &hints, &res) != 0 || !res,
    (record_err_code(NET_ERR), (CInAddr *)NULL));
  if (res->ai_addrlen > sizeof(((CInAddr *)0)->u)) {
    freeaddrinfo(res);
    record_err_code(NET_EINVAL);
    return NULL;
  }
  CInAddr *ret = A_CALLOC(sizeof *ret, NULL);
  if (!ret) { freeaddrinfo(res); return NULL; }
  memcpy(&ret->u, res->ai_addr, res->ai_addrlen);
  ret->len = (socklen_t)res->ai_addrlen;
  freeaddrinfo(res);
  if (fam == AF_INET6) ret->u.in6.sin6_port = htons((uint16_t)port);
  else ret->u.in4.sin_port = htons((uint16_t)port);
  ret->port = port;
  ret->address = A_STRDUP(host, NULL);
  tls_last_net_err = NET_OK;
  return ret;
}

int64_t NetUDPSendTo(int64_t s, char *buf, int64_t len, CInAddr *to) {
  P(len < 0 || !buf || !to, record_err_code(NET_ERR));
#if defined(AIWN_RING_SOCK) && AIWN_RING_SOCK
  struct iovec vec = {.iov_base = buf, .iov_len = (size_t)len};
  struct msghdr msg = {.msg_name = &to->u, .msg_namelen = to->len,
                       .msg_iov = &vec, .msg_iovlen = 1};
  struct io_uring_sqe op = {.opcode = IORING_OP_SENDMSG, .fd = (int)s,
                            .addr = (uintptr_t)&msg, .len = 1};
  int res;
  if (ring_one_op(&op, &res)) return net_ring_done(res, 0);
#endif
  return net_finish(sendto((aiwn_sock_t)s, buf, (size_t)len, MSG_NOSIGNAL, &to->u.sa, to->len));
}

void NetUDPAddrDel(CInAddr *a) {
  PV(!a);
  A_FREE(a->address);
  A_FREE(a);
}
