#ifndef _DEFAULT_SOURCE
#  define _DEFAULT_SOURCE
#endif
#include "aiwn_fs.h"
#include "aiwn_mem.h"
#include "aiwn_sock.h"
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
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

/* Attempt io_uring socket() if available. Returns 1 if ring handled it (fd or
 * -errno in *out), 0 if caller should fall back to POSIX socket() with errno. */
static int AiwnRingSocketNew(int family, int type, int protocol, int *out) {
#    ifdef IORING_SETUP_SINGLE_ISSUER // Headers with IORING_OP_SOCKET.
  struct io_uring_sqe op = {.opcode = IORING_OP_SOCKET,
                            .fd = family, .off = type, .len = protocol};
  if (AiwnRingOne(&op, out))
    return 1;
#    endif
  (void)family; (void)type; (void)protocol; (void)out;
  return 0;
}

/* Attempt io_uring send/recv; returns 1 if ring handled it (bytes or -errno in
 * *out), 0 if caller should fall back to POSIX send()/recv() with errno. */
static int AiwnRingStreamIO(int fd, char *data, int64_t len, bool sending,
                            int *out) {
  if (!len)
    return 0;
  struct io_uring_sqe op = {.opcode = sending ? IORING_OP_SEND : IORING_OP_RECV,
                            .fd = fd, .addr = (uintptr_t)data,
                            .len = len > INT32_MAX ? INT32_MAX : (unsigned)len,
                            .msg_flags = sending ? MSG_NOSIGNAL : 0};
  return AiwnRingOne(&op, out) ? 1 : 0;
}
#  endif

static void InitSock(void) {
  // Ignore SIGPIPE once so closed peer sockets return EPIPE instead of killing the process.
  static int done;
  if (!done) {
    signal(SIGPIPE, SIG_IGN);
    done = 1;
  }
}
#else
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0603
#  endif
#  include <winsock2.h>
#  include <windows.h>
#  include <iphlpapi.h>
#  include <ws2tcpip.h>
static int64_t was_init = 0;
WSADATA ws_data;

static void InitWS2(void) {
  if (!was_init) {
    WSAStartup(MAKEWORD(2, 2), &ws_data);
    was_init = 1;
  }
}
#endif

#ifndef MSG_NOSIGNAL
#  define MSG_NOSIGNAL 0
#endif

static _Thread_local int64_t tls_last_net_err = NET_OK;

static int64_t map_sys_err(int err) {
  if (err == 0)
    return NET_OK;
#ifdef _WIN32
  switch (err) {
  case WSAEWOULDBLOCK: return NET_EAGAIN;
  case WSAEINPROGRESS:
  case WSAEALREADY:    return NET_EINPROGRESS;
  case WSAECONNRESET:
  case WSAECONNABORTED:return NET_ECONNRESET;
  case WSAESHUTDOWN:   return NET_EPIPE;
  case WSAETIMEDOUT:   return NET_ETIMEDOUT;
  case WSAEADDRINUSE:  return NET_EADDRINUSE;
  case WSAECONNREFUSED:return NET_ECONNREFUSED;
  case WSAEINVAL:      return NET_EINVAL;
  case WSAEMSGSIZE:    return NET_EMSGSIZE;
  case WSAENOTCONN:    return NET_ENOTCONN;
  default:             return NET_ERR;
  }
#else
  switch (err) {
  case EAGAIN:
#  if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
  case EWOULDBLOCK:
#  endif
    return NET_EAGAIN;
  case EINPROGRESS:
  case EALREADY:    return NET_EINPROGRESS;
  case ECONNRESET:
  case ECONNABORTED:return NET_ECONNRESET;
  case EPIPE:       return NET_EPIPE;
  case ETIMEDOUT:   return NET_ETIMEDOUT;
  case EADDRINUSE:  return NET_EADDRINUSE;
  case ECONNREFUSED:return NET_ECONNREFUSED;
  case EINVAL:      return NET_EINVAL;
  case EMSGSIZE:    return NET_EMSGSIZE;
  case ENOTCONN:    return NET_ENOTCONN;
  default:          return NET_ERR;
  }
#endif
}

static int64_t record_sys_err(void) {
#ifdef _WIN32
  int err = WSAGetLastError();
#else
  int err = errno;
#endif
  tls_last_net_err = map_sys_err(err);
  return tls_last_net_err;
}

static int64_t record_err_code(int64_t code) {
  tls_last_net_err = code;
  return code;
}

int64_t NetLastError(void) {
  return tls_last_net_err;
}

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

typedef struct CNetAddr {
  struct addrinfo *ai;
} CNetAddr;

int64_t NetIP4ByHost(char *host) {
  CNetAddr *addr = NetAddrNew(host, 0, 4);
  if (!addr || !addr->ai)
    return 0;
  /* Read s_addr directly instead of non-reentrant inet_ntoa/inet_addr. */
  uint32_t ip = ((const struct sockaddr_in *)addr->ai->ai_addr)->sin_addr.s_addr;
  NetAddrDel(addr);
  return (int64_t)ip;
}

static void apply_default_sock_flags(int64_t s) {
#ifndef _WIN32
  int flags = fcntl((int)s, F_GETFD, 0);
  if (flags >= 0)
    fcntl((int)s, F_SETFD, flags | FD_CLOEXEC);
#  ifdef SO_NOSIGPIPE
  int nosig = 1;
  setsockopt((int)s, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#  endif
#  if defined(__FreeBSD__) || defined(__linux__) || defined(__APPLE__) || \
      defined(__OpenBSD__) || defined(__NetBSD__)
  int yes = 1;
  setsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#  endif
#else
  (void)s;
#endif
}

// ipv is either 4 or 6
int64_t NetSocketNew(int64_t ipv) {
#ifdef _WIN32
  InitWS2();
#else
  InitSock();
#endif
  int fam = (ipv == 4) ? AF_INET : (ipv == 6 ? AF_INET6 : -1);
  if (fam < 0)
    return record_err_code(NET_EINVAL);
  int64_t s;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  int ring_res;
  if (AiwnRingSocketNew(fam, SOCK_STREAM, IPPROTO_TCP, &ring_res)) {
    if (ring_res < 0)
      return record_err_code(map_sys_err(-ring_res));
    s = ring_res;
  } else {
    s = socket(fam, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0)
      return record_sys_err();
  }
#elif defined(_WIN32)
  SOCKET ws = socket(fam, SOCK_STREAM, IPPROTO_TCP);
  s = (ws == INVALID_SOCKET) ? -1 : (int64_t)ws;
  if (s < 0)
    return record_sys_err();
#else
  s = socket(fam, SOCK_STREAM, IPPROTO_TCP);
  if (s < 0)
    return record_sys_err();
#endif
  apply_default_sock_flags(s);
  tls_last_net_err = NET_OK;
  return s;
}

// ipv is 4 or 6
CNetAddr *NetAddrNew(char *host, int64_t port, int64_t ipv) {
#ifdef _WIN32
  InitWS2();
#else
  InitSock();
#endif
  int fam = (ipv == 4) ? AF_INET : (ipv == 6 ? AF_INET6 : AF_UNSPEC);
  if (port < 0 || port > 65535) {
    record_err_code(NET_EINVAL);
    return NULL;
  }
  CNetAddr *ret = A_CALLOC(sizeof(CNetAddr), NULL);
  if (!ret)
    return NULL;
  char buf[32];
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = fam;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  snprintf(buf, sizeof(buf), "%lld", (long long)port);
  if (getaddrinfo(host, buf, &hints, &ret->ai) != 0) {
    record_err_code(NET_ERR);
    A_FREE(ret);
    return NULL;
  }
  tls_last_net_err = NET_OK;
  return ret;
}

void NetAddrDel(CNetAddr *addr) {
  if (!addr)
    return;
  if (addr->ai)
    freeaddrinfo(addr->ai);
  A_FREE(addr);
}

int64_t NetConnect(int64_t s, CNetAddr *address) {
  if (!address || !address->ai)
    return record_err_code(NET_EINVAL);
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct io_uring_sqe op = {.opcode = IORING_OP_CONNECT, .fd = (int)s,
                            .addr = (uintptr_t)address->ai->ai_addr,
                            .off = address->ai->ai_addrlen};
  int result;
  if (AiwnRingOne(&op, &result)) {
    if (result < 0)
      return record_err_code(map_sys_err(-result));
    tls_last_net_err = NET_OK;
    return NET_OK;
  }
#endif
  int rc = connect((int)s, address->ai->ai_addr, address->ai->ai_addrlen);
  if (rc < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetConnectTimeout(int64_t s, CNetAddr *address, int64_t timeout_ms) {
  if (!address || !address->ai)
    return record_err_code(NET_EINVAL);
  if (timeout_ms <= 0)
    return NetConnect(s, address);
  int64_t was_nb = NetGetOpt(s, NET_OPT_NONBLOCK);
  if (was_nb < 0)
    was_nb = 0;
  if (!was_nb)
    NetSetOpt(s, NET_OPT_NONBLOCK, 1);
  int64_t rc = NetConnect(s, address);
  if (rc == NET_EINPROGRESS || rc == NET_EAGAIN) {
    int64_t fd = s, ev = NET_POLLOUT, rev = 0;
    int64_t pr = NetPoll(&fd, &ev, &rev, 1, timeout_ms);
    if (pr == 0) {
      rc = record_err_code(NET_ETIMEDOUT);
    } else if (pr < 0) {
      rc = NetLastError();
    } else {
      int64_t so_err = NetGetOpt(s, NET_OPT_ERROR);
      rc = (so_err == 0) ? NET_OK : record_err_code(map_sys_err((int)so_err));
    }
  }
  if (!was_nb)
    NetSetOpt(s, NET_OPT_NONBLOCK, 0);
  if (rc == NET_OK)
    tls_last_net_err = NET_OK;
  return rc;
}

int64_t NetBindIn(int64_t s, CNetAddr *address) {
  if (!address || !address->ai)
    return record_err_code(NET_EINVAL);
  if (bind((int)s, address->ai->ai_addr, address->ai->ai_addrlen) < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetListen(int64_t s, int64_t max) {
  int backlog = (max <= 0 || max > INT_MAX) ? 128 : (int)max;
  if (listen((int)s, backlog) < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetAcceptPeer(int64_t s, CInAddr **peer_out) {
  if (peer_out)
    *peer_out = NULL;
  CInAddr tmp;
  memset(&tmp, 0, sizeof tmp);
  socklen_t alen = sizeof(tmp.u);
  int64_t con = -1;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct io_uring_sqe op = {.opcode = IORING_OP_ACCEPT, .fd = (int)s,
                            .addr = peer_out ? (uintptr_t)&tmp.u.sa : 0,
                            .addr2 = peer_out ? (uintptr_t)&alen : 0};
  int c;
  if (AiwnRingOne(&op, &c)) {
    if (c < 0)
      return record_err_code(map_sys_err(-c));
    con = c;
  } else
#endif
  {
#ifdef _WIN32
    SOCKET ws = accept((SOCKET)s, peer_out ? &tmp.u.sa : NULL,
                       peer_out ? &alen : NULL);
    con = (ws == INVALID_SOCKET) ? -1 : (int64_t)ws;
#else
    con = accept((int)s, peer_out ? &tmp.u.sa : NULL,
                 peer_out ? &alen : NULL);
#endif
    if (con < 0)
      return record_sys_err();
  }
  apply_default_sock_flags(con);
  if (peer_out) {
    tmp.len = alen > (socklen_t)sizeof(tmp.u) ? (socklen_t)sizeof(tmp.u) : alen;
    in_addr_describe(&tmp);
    *peer_out = A_CALLOC(sizeof(CInAddr), NULL);
    if (*peer_out)
      **peer_out = tmp;
    else
      A_FREE(tmp.address);
  }
  tls_last_net_err = NET_OK;
  return con;
}

int64_t NetAccept(int64_t s, CNetAddr **addr) {
  if (addr)
    *addr = NULL;
  return NetAcceptPeer(s, NULL);
}

int64_t NetShutdown(int64_t s, int64_t how) {
  int sh;
#ifdef _WIN32
  sh = (how == NET_SHUT_RD) ? SD_RECEIVE
       : (how == NET_SHUT_WR ? SD_SEND : SD_BOTH);
  if (shutdown((SOCKET)s, sh) != 0)
    return record_sys_err();
#else
  sh = (how == NET_SHUT_RD) ? SHUT_RD
       : (how == NET_SHUT_WR ? SHUT_WR : SHUT_RDWR);
#  if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS && defined(IORING_SETUP_SINGLE_ISSUER)
  struct io_uring_sqe op = {.opcode = IORING_OP_SHUTDOWN, .fd = (int)s,
                            .len = (unsigned)sh};
  int result;
  if (AiwnRingOne(&op, &result)) {
    if (result < 0)
      return record_err_code(map_sys_err(-result));
    tls_last_net_err = NET_OK;
    return NET_OK;
  }
#  endif
  if (shutdown((int)s, sh) < 0)
    return record_sys_err();
#endif
  tls_last_net_err = NET_OK;
  return NET_OK;
}

void NetClose(int64_t s) {
  if (s < 0)
    return;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
#  ifdef IORING_FEAT_EXT_ARG // Headers with IORING_OP_SHUTDOWN.
  // Even ENOTCONN on a listening or unconnected socket must not leak the fd.
  struct io_uring_sqe ops[2] = {
      {.opcode = IORING_OP_SHUTDOWN, .fd = (int)s, .len = SHUT_RDWR,
       .flags = IOSQE_IO_HARDLINK},
      {.opcode = IORING_OP_CLOSE, .fd = (int)s}};
  int result[2];
  if (AiwnRingRun(ops, 2, result)) {
    if (result[1] == -ECANCELED)
      close((int)s);
    return;
  }
#  endif
  shutdown((int)s, SHUT_RDWR);
  close((int)s);
#elif !defined(_WIN32)
  shutdown((int)s, SHUT_RDWR);
  close((int)s);
#else
  shutdown((SOCKET)s, SD_BOTH);
  closesocket((SOCKET)s);
#endif
}

int64_t NetWrite(int64_t s, char *data, int64_t len) {
  if (len < 0 || !data)
    return record_err_code(NET_ERR);
  if (len == 0)
    return 0;
#ifdef _WIN32
  int chunk = len > INT_MAX ? INT_MAX : (int)len;
  int r = send((SOCKET)s, data, chunk, 0);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return r;
#elif AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  int ring_res;
  if (AiwnRingStreamIO((int)s, data, len, true, &ring_res)) {
    if (ring_res < 0)
      return record_err_code(map_sys_err(-ring_res));
    tls_last_net_err = NET_OK;
    return ring_res;
  }
  ssize_t r = send((int)s, data, (size_t)len, MSG_NOSIGNAL);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return (int64_t)r;
#else
  ssize_t r = send((int)s, data, (size_t)len, MSG_NOSIGNAL);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return (int64_t)r;
#endif
}

int64_t NetRead(int64_t s, char *data, int64_t len) {
  if (len < 0 || !data)
    return record_err_code(NET_ERR);
  if (len == 0)
    return 0;
#ifdef _WIN32
  int chunk = len > INT_MAX ? INT_MAX : (int)len;
  int r = recv((SOCKET)s, data, chunk, 0);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return r;
#elif AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  int ring_res;
  if (AiwnRingStreamIO((int)s, data, len, false, &ring_res)) {
    if (ring_res < 0)
      return record_err_code(map_sys_err(-ring_res));
    tls_last_net_err = NET_OK;
    return ring_res;
  }
  ssize_t r = recv((int)s, data, (size_t)len, 0);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return (int64_t)r;
#else
  ssize_t r = recv((int)s, data, (size_t)len, 0);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return (int64_t)r;
#endif
}

int64_t NetSendVec(int64_t s, char **bufs, int64_t *lens, int64_t count) {
  if (!bufs || !lens || count <= 0)
    return record_err_code(NET_EINVAL);
  enum { VEC_STACK = 16 };
  if (count > 1024)
    count = 1024;
#ifdef _WIN32
  WSABUF stack_w[VEC_STACK];
  WSABUF *w = count <= VEC_STACK ? stack_w : malloc(sizeof *w * (size_t)count);
  if (!w)
    return record_err_code(NET_ERR);
  DWORD n = 0;
  for (int64_t i = 0; i < count; i++) {
    if (lens[i] < 0 || (!bufs[i] && lens[i] > 0)) {
      if (w != stack_w) free(w);
      return record_err_code(NET_EINVAL);
    }
    if (lens[i] == 0) continue;
    w[n].buf = bufs[i];
    w[n].len = lens[i] > ULONG_MAX ? ULONG_MAX : (ULONG)lens[i];
    n++;
  }
  DWORD sent = 0;
  int rc = n ? WSASend((SOCKET)s, w, n, &sent, 0, NULL, NULL) : 0;
  if (w != stack_w) free(w);
  if (rc != 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return (int64_t)sent;
#else
  struct iovec stack_v[VEC_STACK];
  struct iovec *v = count <= VEC_STACK ? stack_v : malloc(sizeof *v * (size_t)count);
  if (!v)
    return record_err_code(NET_ERR);
  size_t n = 0;
  for (int64_t i = 0; i < count; i++) {
    if (lens[i] < 0 || (!bufs[i] && lens[i] > 0)) {
      if (v != stack_v) free(v);
      return record_err_code(NET_EINVAL);
    }
    if (lens[i] == 0) continue;
    v[n].iov_base = bufs[i];
    v[n].iov_len = (size_t)lens[i];
    n++;
  }
  if (!n) {
    if (v != stack_v) free(v);
    return 0;
  }
  struct msghdr msg;
  memset(&msg, 0, sizeof msg);
  msg.msg_iov = v;
  msg.msg_iovlen = (int)n;
  ssize_t r;
#  if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct io_uring_sqe op = {.opcode = IORING_OP_SENDMSG, .fd = (int)s,
                            .addr = (uintptr_t)&msg,
                            .msg_flags = MSG_NOSIGNAL};
  int res;
  if (AiwnRingOne(&op, &res)) {
    if (v != stack_v) free(v);
    if (res < 0)
      return record_err_code(map_sys_err(-res));
    tls_last_net_err = NET_OK;
    return res;
  }
#  endif
  r = sendmsg((int)s, &msg, MSG_NOSIGNAL);
  if (v != stack_v) free(v);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return (int64_t)r;
#endif
}

int64_t NetSetOpt(int64_t s, int64_t opt, int64_t val) {
  int v = (int)val;
  int rc = 0;
  switch (opt) {
  case NET_OPT_NODELAY:
    rc = setsockopt((int)s, IPPROTO_TCP, TCP_NODELAY, (const char *)&v, sizeof v);
    break;
  case NET_OPT_REUSEADDR:
    rc = setsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, (const char *)&v, sizeof v);
    break;
  case NET_OPT_REUSEPORT:
#if defined(SO_REUSEPORT) && !defined(_WIN32)
    rc = setsockopt((int)s, SOL_SOCKET, SO_REUSEPORT, (const char *)&v, sizeof v);
#else
    rc = 0;
#endif
    break;
  case NET_OPT_KEEPALIVE:
    rc = setsockopt((int)s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&v, sizeof v);
    break;
  case NET_OPT_NONBLOCK:
#ifdef _WIN32
    {
      u_long mode = val ? 1 : 0;
      rc = ioctlsocket((SOCKET)s, FIONBIO, &mode);
    }
#else
    {
      int fl = fcntl((int)s, F_GETFL, 0);
      if (fl < 0)
        return record_sys_err();
      fl = val ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK);
      rc = fcntl((int)s, F_SETFL, fl);
    }
#endif
    break;
  case NET_OPT_RCVTIMEO_MS:
  case NET_OPT_SNDTIMEO_MS: {
    int so = (opt == NET_OPT_RCVTIMEO_MS) ? SO_RCVTIMEO : SO_SNDTIMEO;
    if (val < 0) val = 0;
#ifdef _WIN32
    DWORD ms = (DWORD)val;
    rc = setsockopt((SOCKET)s, SOL_SOCKET, so, (const char *)&ms, sizeof ms);
#else
    struct timeval tv;
    tv.tv_sec = (time_t)(val / 1000);
    tv.tv_usec = (suseconds_t)((val % 1000) * 1000);
    rc = setsockopt((int)s, SOL_SOCKET, so, &tv, sizeof tv);
#endif
    break;
  }
  case NET_OPT_RCVBUF:
    rc = setsockopt((int)s, SOL_SOCKET, SO_RCVBUF, (const char *)&v, sizeof v);
    break;
  case NET_OPT_SNDBUF:
    rc = setsockopt((int)s, SOL_SOCKET, SO_SNDBUF, (const char *)&v, sizeof v);
    break;
  case NET_OPT_V6ONLY:
#ifdef IPV6_V6ONLY
    rc = setsockopt((int)s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&v, sizeof v);
#else
    rc = 0;
#endif
    break;
  default:
    return record_err_code(NET_EINVAL);
  }
  if (rc != 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetGetOpt(int64_t s, int64_t opt) {
  int v = 0;
  socklen_t len = sizeof v;
  switch (opt) {
  case NET_OPT_NODELAY:
    if (getsockopt((int)s, IPPROTO_TCP, TCP_NODELAY, (char *)&v, &len) != 0)
      return record_sys_err();
    return v;
  case NET_OPT_REUSEADDR:
    if (getsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, (char *)&v, &len) != 0)
      return record_sys_err();
    return v;
  case NET_OPT_KEEPALIVE:
    if (getsockopt((int)s, SOL_SOCKET, SO_KEEPALIVE, (char *)&v, &len) != 0)
      return record_sys_err();
    return v;
  case NET_OPT_NONBLOCK:
#ifdef _WIN32
    return 0;
#else
    {
      int fl = fcntl((int)s, F_GETFL, 0);
      if (fl < 0)
        return record_sys_err();
      return (fl & O_NONBLOCK) ? 1 : 0;
    }
#endif
  case NET_OPT_RCVBUF:
    if (getsockopt((int)s, SOL_SOCKET, SO_RCVBUF, (char *)&v, &len) != 0)
      return record_sys_err();
    return v;
  case NET_OPT_SNDBUF:
    if (getsockopt((int)s, SOL_SOCKET, SO_SNDBUF, (char *)&v, &len) != 0)
      return record_sys_err();
    return v;
  case NET_OPT_ERROR:
    if (getsockopt((int)s, SOL_SOCKET, SO_ERROR, (char *)&v, &len) != 0)
      return record_sys_err();
    return v;
  default:
    return record_err_code(NET_EINVAL);
  }
}

static CInAddr *query_sock_addr(int64_t s, bool peer) {
  CInAddr tmp;
  memset(&tmp, 0, sizeof tmp);
  socklen_t alen = sizeof(tmp.u);
  int rc = peer ? getpeername((int)s, &tmp.u.sa, &alen)
                : getsockname((int)s, &tmp.u.sa, &alen);
  if (rc != 0) {
    record_sys_err();
    return NULL;
  }
  tmp.len = alen > (socklen_t)sizeof(tmp.u) ? (socklen_t)sizeof(tmp.u) : alen;
  in_addr_describe(&tmp);
  CInAddr *ret = A_CALLOC(sizeof(CInAddr), NULL);
  if (!ret) {
    A_FREE(tmp.address);
    return NULL;
  }
  *ret = tmp;
  tls_last_net_err = NET_OK;
  return ret;
}

CInAddr *NetLocalAddr(int64_t s) { return query_sock_addr(s, false); }
CInAddr *NetPeerAddr(int64_t s) { return query_sock_addr(s, true); }

static short net_ev_to_poll(int64_t ev) {
  short pe = 0;
  if (ev & NET_POLLIN)  pe |= POLLIN;
  if (ev & NET_POLLOUT) pe |= POLLOUT;
  return pe;
}

static int64_t poll_to_net_ev(short re) {
  int64_t ev = 0;
  if (re & POLLIN)   ev |= NET_POLLIN;
  if (re & POLLOUT)  ev |= NET_POLLOUT;
  if (re & POLLERR)  ev |= NET_POLLERR;
  if (re & POLLHUP)  ev |= NET_POLLHUP;
  if (re & POLLNVAL) ev |= NET_POLLNVAL;
  return ev;
}

int64_t NetPoll(int64_t *fds, int64_t *events, int64_t *revents,
                int64_t count, int64_t timeout_ms) {
  if (count <= 0 || !fds || !events || !revents)
    return record_err_code(NET_EINVAL);
  enum { POLL_STACK = 64 };
  int to = (timeout_ms < 0) ? -1 : (timeout_ms > INT_MAX ? INT_MAX : (int)timeout_ms);
#ifdef _WIN32
  WSAPOLLFD stack_p[POLL_STACK];
  WSAPOLLFD *pf = count <= POLL_STACK ? stack_p : malloc(sizeof *pf * (size_t)count);
  if (!pf) return record_err_code(NET_ERR);
  for (int64_t i = 0; i < count; i++) {
    pf[i].fd = (SOCKET)fds[i];
    pf[i].events = net_ev_to_poll(events[i]);
    pf[i].revents = 0;
  }
  int r = WSAPoll(pf, (ULONG)count, to);
#else
  struct pollfd stack_p[POLL_STACK];
  struct pollfd *pf = count <= POLL_STACK ? stack_p : malloc(sizeof *pf * (size_t)count);
  if (!pf) return record_err_code(NET_ERR);
  for (int64_t i = 0; i < count; i++) {
    pf[i].fd = (int)fds[i];
    pf[i].events = net_ev_to_poll(events[i]);
    pf[i].revents = 0;
  }
  int r;
  do {
    r = poll(pf, (nfds_t)count, to);
  } while (r < 0 && errno == EINTR);
#endif
  if (r < 0) {
    if (pf != stack_p) free(pf);
    return record_sys_err();
  }
  for (int64_t i = 0; i < count; i++)
    revents[i] = poll_to_net_ev(pf[i].revents);
  if (pf != stack_p) free(pf);
  tls_last_net_err = NET_OK;
  return r;
}

static int64_t _PollFor(int64_t _for, int64_t argc, int64_t *argv) {
  int64_t idx, found = -1;
  if (argc <= 0 || !argv)
    return -1;
  enum { POLL_STACK = 64 };
#ifdef _WIN32
  WSAPOLLFD poll_stack[POLL_STACK];
  WSAPOLLFD *poll_for = argc <= POLL_STACK ? poll_stack
                                            : malloc(sizeof *poll_for * (size_t)argc);
  if (!poll_for) return -1;
  for (idx = 0; idx != argc; idx++) {
    poll_for[idx].fd = (SOCKET)argv[idx];
    poll_for[idx].events = (short)_for;
    poll_for[idx].revents = 0;
  }
  WSAPoll(poll_for, (ULONG)argc, 0);
#else
  struct pollfd poll_stack[POLL_STACK];
  struct pollfd *poll_for = argc <= POLL_STACK ? poll_stack
                                                : malloc(sizeof *poll_for * (size_t)argc);
  if (!poll_for) return -1;
  for (idx = 0; idx != argc; idx++) {
    poll_for[idx].fd = (int)argv[idx];
    poll_for[idx].events = (short)_for;
    poll_for[idx].revents = 0;
  }
  poll(poll_for, (nfds_t)argc, 0);
#endif
  for (idx = 0; idx != argc; idx++) {
    if (poll_for[idx].revents & POLLHUP) {
      if (_for & POLLHUP) {
        found = idx;
        break;
      }
      continue;
    }
    if (poll_for[idx].revents & _for) {
      found = idx;
      break;
    }
  }
  if (poll_for != poll_stack)
    free(poll_for);
  return found;
}
int64_t NetPollForRead(int64_t argc, int64_t *argv) { return _PollFor(POLLIN, argc, argv); }
int64_t NetPollForWrite(int64_t argc, int64_t *argv) { return _PollFor(POLLOUT, argc, argv); }
int64_t NetPollForHangup(int64_t argc, int64_t *argv) { return _PollFor(POLLHUP, argc, argv); }

/* ---- Scalable Event Multiplexer (epoll / kqueue / poll fallback) ---- */

typedef struct NetMuxEntry {
  int64_t fd;
  int64_t events;
  int64_t udata;
} NetMuxEntry;

typedef struct CNetMux {
#if defined(AIWN_MUX_EPOLL) || defined(AIWN_MUX_KQUEUE)
  int kfd;
#endif
  NetMuxEntry *entries;
  size_t count, cap;
} CNetMux;

static int mux_find(const CNetMux *m, int64_t fd) {
  for (size_t i = 0; i < m->count; i++)
    if (m->entries[i].fd == fd)
      return (int)i;
  return -1;
}

static int mux_upsert(CNetMux *m, int64_t fd, int64_t events, int64_t udata) {
  int idx = mux_find(m, fd);
  if (idx >= 0) {
    m->entries[idx].events = events;
    m->entries[idx].udata = udata;
    return idx;
  }
  if (m->count == m->cap) {
    size_t ncap = m->cap ? m->cap * 2 : 64;
    NetMuxEntry *p = realloc(m->entries, ncap * sizeof *p);
    if (!p) return -1;
    m->entries = p;
    m->cap = ncap;
  }
  m->entries[m->count] = (NetMuxEntry){fd, events, udata};
  return (int)(m->count++);
}

CNetMux *NetMuxNew(void) {
  CNetMux *m = calloc(1, sizeof *m);
  if (!m) return NULL;
#if defined(AIWN_MUX_EPOLL)
  m->kfd = epoll_create1(EPOLL_CLOEXEC);
  if (m->kfd < 0) {
    record_sys_err();
    free(m);
    return NULL;
  }
#elif defined(AIWN_MUX_KQUEUE)
  m->kfd = kqueue();
  if (m->kfd < 0) {
    record_sys_err();
    free(m);
    return NULL;
  }
  fcntl(m->kfd, F_SETFD, FD_CLOEXEC);
#endif
  tls_last_net_err = NET_OK;
  return m;
}

int64_t NetMuxAdd(CNetMux *m, int64_t fd, int64_t events, int64_t udata) {
  if (!m || fd < 0)
    return record_err_code(NET_EINVAL);
  if (mux_upsert(m, fd, events, udata) < 0)
    return record_err_code(NET_ERR);
#if defined(AIWN_MUX_EPOLL)
  struct epoll_event ev;
  memset(&ev, 0, sizeof ev);
  if (events & NET_POLLIN)  ev.events |= EPOLLIN;
  if (events & NET_POLLOUT) ev.events |= EPOLLOUT;
  ev.data.fd = (int)fd;
  if (epoll_ctl(m->kfd, EPOLL_CTL_ADD, (int)fd, &ev) < 0) {
    if (errno == EEXIST) {
      if (epoll_ctl(m->kfd, EPOLL_CTL_MOD, (int)fd, &ev) < 0)
        return record_sys_err();
    } else {
      return record_sys_err();
    }
  }
#elif defined(AIWN_MUX_KQUEUE)
  struct kevent kev[2];
  int n = 0;
  EV_SET(&kev[n++], (uintptr_t)fd, EVFILT_READ,
         (events & NET_POLLIN) ? (EV_ADD | EV_ENABLE) : (EV_ADD | EV_DISABLE),
         0, 0, (void *)(intptr_t)udata);
  EV_SET(&kev[n++], (uintptr_t)fd, EVFILT_WRITE,
         (events & NET_POLLOUT) ? (EV_ADD | EV_ENABLE) : (EV_ADD | EV_DISABLE),
         0, 0, (void *)(intptr_t)udata);
  if (kevent(m->kfd, kev, n, NULL, 0, NULL) < 0)
    return record_sys_err();
#endif
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetMuxMod(CNetMux *m, int64_t fd, int64_t events, int64_t udata) {
  if (!m || fd < 0)
    return record_err_code(NET_EINVAL);
  if (mux_upsert(m, fd, events, udata) < 0)
    return record_err_code(NET_ERR);
#if defined(AIWN_MUX_EPOLL)
  struct epoll_event ev;
  memset(&ev, 0, sizeof ev);
  if (events & NET_POLLIN)  ev.events |= EPOLLIN;
  if (events & NET_POLLOUT) ev.events |= EPOLLOUT;
  ev.data.fd = (int)fd;
  if (epoll_ctl(m->kfd, EPOLL_CTL_MOD, (int)fd, &ev) < 0)
    return record_sys_err();
#elif defined(AIWN_MUX_KQUEUE)
  struct kevent kev[2];
  int n = 0;
  EV_SET(&kev[n++], (uintptr_t)fd, EVFILT_READ,
         (events & NET_POLLIN) ? (EV_ADD | EV_ENABLE) : (EV_ADD | EV_DISABLE),
         0, 0, (void *)(intptr_t)udata);
  EV_SET(&kev[n++], (uintptr_t)fd, EVFILT_WRITE,
         (events & NET_POLLOUT) ? (EV_ADD | EV_ENABLE) : (EV_ADD | EV_DISABLE),
         0, 0, (void *)(intptr_t)udata);
  if (kevent(m->kfd, kev, n, NULL, 0, NULL) < 0)
    return record_sys_err();
#endif
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetMuxDel(CNetMux *m, int64_t fd) {
  if (!m || fd < 0)
    return record_err_code(NET_EINVAL);
  int idx = mux_find(m, fd);
  if (idx >= 0) {
    m->entries[idx] = m->entries[m->count - 1];
    m->count--;
  }
#if defined(AIWN_MUX_EPOLL)
  epoll_ctl(m->kfd, EPOLL_CTL_DEL, (int)fd, NULL);
#elif defined(AIWN_MUX_KQUEUE)
  struct kevent kev[2];
  EV_SET(&kev[0], (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
  EV_SET(&kev[1], (uintptr_t)fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
  kevent(m->kfd, kev, 2, NULL, 0, NULL);
#endif
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetMuxWait(CNetMux *m, int64_t *fds_out, int64_t *events_out,
                   int64_t *udata_out, int64_t max_events, int64_t timeout_ms) {
  if (!m || !fds_out || !events_out || max_events <= 0)
    return record_err_code(NET_EINVAL);
  int cap = max_events > 256 ? 256 : (int)max_events;
#if defined(AIWN_MUX_EPOLL)
  int to = (timeout_ms < 0) ? -1 : (timeout_ms > INT_MAX ? INT_MAX : (int)timeout_ms);
  struct epoll_event evs[256];
  int n;
  do {
    n = epoll_wait(m->kfd, evs, cap, to);
  } while (n < 0 && errno == EINTR);
  if (n < 0)
    return record_sys_err();
  for (int i = 0; i < n; i++) {
    int64_t fd = evs[i].data.fd;
    int64_t rev = 0;
    if (evs[i].events & EPOLLIN)  rev |= NET_POLLIN;
    if (evs[i].events & EPOLLOUT) rev |= NET_POLLOUT;
    if (evs[i].events & EPOLLERR) rev |= NET_POLLERR;
    if (evs[i].events & EPOLLHUP) rev |= NET_POLLHUP;
    fds_out[i] = fd;
    events_out[i] = rev;
    if (udata_out) {
      int idx = mux_find(m, fd);
      udata_out[i] = idx >= 0 ? m->entries[idx].udata : 0;
    }
  }
  tls_last_net_err = NET_OK;
  return n;
#elif defined(AIWN_MUX_KQUEUE)
  int to = (timeout_ms < 0) ? -1 : (timeout_ms > INT_MAX ? INT_MAX : (int)timeout_ms);
  struct kevent evs[256];
  struct timespec ts, *tsp = NULL;
  if (to >= 0) {
    ts.tv_sec = to / 1000;
    ts.tv_nsec = (long)(to % 1000) * 1000000L;
    tsp = &ts;
  }
  int n;
  do {
    n = kevent(m->kfd, NULL, 0, evs, cap, tsp);
  } while (n < 0 && errno == EINTR);
  if (n < 0)
    return record_sys_err();
  for (int i = 0; i < n; i++) {
    int64_t rev = 0;
    if (evs[i].filter == EVFILT_READ)  rev |= NET_POLLIN;
    if (evs[i].filter == EVFILT_WRITE) rev |= NET_POLLOUT;
    if (evs[i].flags & EV_EOF)         rev |= NET_POLLHUP;
    if (evs[i].flags & EV_ERROR)       rev |= NET_POLLERR;
    fds_out[i] = (int64_t)evs[i].ident;
    events_out[i] = rev;
    if (udata_out)
      udata_out[i] = (int64_t)(intptr_t)evs[i].udata;
  }
  tls_last_net_err = NET_OK;
  return n;
#else
  if (m->count == 0)
    return 0;
  size_t cnt = m->count;
  int64_t *pfds = malloc(cnt * sizeof *pfds);
  int64_t *pevs = malloc(cnt * sizeof *pevs);
  int64_t *prev = malloc(cnt * sizeof *prev);
  if (!pfds || !pevs || !prev) {
    free(pfds); free(pevs); free(prev);
    return record_err_code(NET_ERR);
  }
  for (size_t i = 0; i < cnt; i++) {
    pfds[i] = m->entries[i].fd;
    pevs[i] = m->entries[i].events;
    prev[i] = 0;
  }
  int64_t r = NetPoll(pfds, pevs, prev, (int64_t)cnt, timeout_ms);
  int64_t out_n = 0;
  if (r > 0) {
    for (size_t i = 0; i < cnt && out_n < cap; i++) {
      if (prev[i]) {
        fds_out[out_n] = pfds[i];
        events_out[out_n] = prev[i];
        if (udata_out)
          udata_out[out_n] = m->entries[i].udata;
        out_n++;
      }
    }
  }
  free(pfds); free(pevs); free(prev);
  return r < 0 ? r : out_n;
#endif
}

void NetMuxFree(CNetMux *m) {
  if (!m) return;
#if defined(AIWN_MUX_EPOLL) || defined(AIWN_MUX_KQUEUE)
  if (m->kfd >= 0)
    close(m->kfd);
#endif
  free(m->entries);
  free(m);
}

/* ---- UDP section ---- */

int64_t NetUDPSocketNew(int64_t ipv) {
#ifdef _WIN32
  InitWS2();
#else
  InitSock();
#endif
  int fam = (ipv == 4) ? AF_INET : (ipv == 6 ? AF_INET6 : -1);
  if (fam < 0)
    return record_err_code(NET_EINVAL);
  int64_t s;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  int ring_res;
  if (AiwnRingSocketNew(fam, SOCK_DGRAM, 0, &ring_res)) {
    if (ring_res < 0)
      return record_err_code(map_sys_err(-ring_res));
    s = ring_res;
  } else {
    s = socket(fam, SOCK_DGRAM, 0);
    if (s < 0)
      return record_sys_err();
  }
#elif defined(_WIN32)
  SOCKET ws = socket(fam, SOCK_DGRAM, 0);
  s = (ws == INVALID_SOCKET) ? -1 : (int64_t)ws;
  if (s < 0)
    return record_sys_err();
#else
  s = socket(fam, SOCK_DGRAM, 0);
  if (s < 0)
    return record_sys_err();
#endif
  apply_default_sock_flags(s);
#ifdef _WIN32
  u_long mode = 1;
  ioctlsocket((SOCKET)s, FIONBIO, &mode);
#elif defined(__FreeBSD__) || defined(__linux__) || defined(__APPLE__) || \
      defined(__OpenBSD__) || defined(__NetBSD__)
  struct timeval read_timeout = {0, 3000};
  setsockopt((int)s, SOL_SOCKET, SO_RCVTIMEO, &read_timeout, sizeof read_timeout);
#endif
  tls_last_net_err = NET_OK;
  return s;
}

int64_t NetUDPBind(int64_t s, CInAddr *addr) {
  if (!addr || !addr->len)
    return record_err_code(NET_EINVAL);
  if (bind((int)s, &addr->u.sa, addr->len) < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return NET_OK;
}

int64_t NetUDPRecvFrom(int64_t s, char *buf, int64_t len, CInAddr **from) {
  if (len < 0 || !buf)
    return record_err_code(NET_ERR);
  if (from)
    *from = NULL;
  CInAddr tmp;
  memset(&tmp, 0, sizeof tmp);
  socklen_t alen = sizeof(tmp.u);
  int64_t r = recvfrom((int)s, buf, (size_t)len, 0, &tmp.u.sa, &alen);
  if (r < 0)
    return record_sys_err();
  tmp.len = alen > (socklen_t)sizeof(tmp.u) ? (socklen_t)sizeof(tmp.u) : alen;
  in_addr_describe(&tmp);
  if (from) {
    *from = A_CALLOC(sizeof(CInAddr), NULL);
    if (*from)
      **from = tmp;
    else
      A_FREE(tmp.address);
  } else {
    A_FREE(tmp.address);
  }
  tls_last_net_err = NET_OK;
  return r;
}

CInAddr *NetUDPAddrNew(char *host, int64_t port, int64_t ipv) {
#ifdef _WIN32
  InitWS2();
#else
  InitSock();
#endif
  int fam = (ipv == 4) ? AF_INET : (ipv == 6 ? AF_INET6 : -1);
  if (fam < 0 || !host || port < 0 || port > 65535) {
    record_err_code(NET_EINVAL);
    return NULL;
  }
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = fam;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
    record_err_code(NET_ERR);
    return NULL;
  }
  if (res->ai_addrlen > sizeof(((CInAddr *)0)->u)) {
    freeaddrinfo(res);
    record_err_code(NET_EINVAL);
    return NULL;
  }
  CInAddr *ret = A_CALLOC(sizeof(CInAddr), NULL);
  if (!ret) {
    freeaddrinfo(res);
    return NULL;
  }
  memcpy(&ret->u, res->ai_addr, res->ai_addrlen);
  ret->len = (socklen_t)res->ai_addrlen;
  freeaddrinfo(res);
  if (fam == AF_INET6)
    ret->u.in6.sin6_port = htons((uint16_t)port);
  else
    ret->u.in4.sin_port = htons((uint16_t)port);
  ret->port = port;
  ret->address = A_STRDUP(host, NULL);
  tls_last_net_err = NET_OK;
  return ret;
}

int64_t NetUDPSendTo(int64_t s, char *buf, int64_t len, CInAddr *to) {
  if (len < 0 || !buf || !to)
    return record_err_code(NET_ERR);
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct iovec vec = {.iov_base = buf, .iov_len = (size_t)len};
  struct msghdr msg = {.msg_name = &to->u, .msg_namelen = to->len,
                       .msg_iov = &vec, .msg_iovlen = 1};
  struct io_uring_sqe op = {.opcode = IORING_OP_SENDMSG, .fd = (int)s,
                            .addr = (uintptr_t)&msg, .len = 1};
  int result;
  if (AiwnRingOne(&op, &result)) {
    if (result < 0)
      return record_err_code(map_sys_err(-result));
    tls_last_net_err = NET_OK;
    return result;
  }
#endif
  int64_t r = sendto((int)s, buf, (size_t)len, MSG_NOSIGNAL, &to->u.sa, to->len);
  if (r < 0)
    return record_sys_err();
  tls_last_net_err = NET_OK;
  return r;
}

void NetUDPAddrDel(CInAddr *a) {
  if (!a)
    return;
  A_FREE(a->address);
  A_FREE(a);
}
