#ifndef _DEFAULT_SOURCE
#  define _DEFAULT_SOURCE
#endif
#include "aiwn_fs.h"
#include "aiwn_mem.h"
#include "aiwn_sock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN64
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <poll.h>
#  include <signal.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <unistd.h>
#  if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
#    include <errno.h>
#    include <linux/io_uring.h>
#    include <sys/uio.h>

static int AiwnSocketNew(int family, int type, int protocol) {
#    ifdef IORING_SETUP_SINGLE_ISSUER // Headers with IORING_OP_SOCKET.
  struct io_uring_sqe op = {.opcode = IORING_OP_SOCKET,
                            .fd = family, .off = type, .len = protocol};
  int result;
  if (AiwnRingOne(&op, &result))
    return result;
#    endif
  return socket(family, type, protocol);
}

static int64_t AiwnStreamIO(int fd, char *data, int64_t len, bool sending) {
  // Unlike file blocks, a stream returns the first short result. Waiting
  // for the entire requested length could deadlock a request/response pair.
  struct io_uring_sqe op = {.opcode = sending ? IORING_OP_SEND : IORING_OP_RECV,
                            .fd = fd, .addr = (uintptr_t)data,
                            .len = len > INT32_MAX ? INT32_MAX : (unsigned)len,
                            .msg_flags = sending ? MSG_NOSIGNAL : 0};
  int result;
  if (len && AiwnRingOne(&op, &result))
    return result;
  return sending ? write(fd, data, len) : read(fd, data, len);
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
#    define _WIN32_WINNT 0x603
#  endif
#  include <winsock2.h>
#  include <windows.h>
#  include <iphlpapi.h>
#  include <ws2tcpip.h>
static int64_t was_init = 0;
WSADATA ws_data;

static void InitWS2(void) {
  WSAStartup(MAKEWORD(2, 2), &ws_data);
  was_init = 1;
}
#endif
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
  } else {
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
  char *a = inet_ntoa(((struct sockaddr_in *)addr->ai->ai_addr)->sin_addr);
  NetAddrDel(addr);
  return inet_addr(a);
}
// ipv is either 4 or 6
int64_t NetSocketNew(int64_t ipv) {
#ifdef _WIN32
  if (!was_init)
    InitWS2();
#else
  InitSock();
#endif
  int64_t fam;
  if (ipv == 4)
    fam = AF_INET;
  else
    fam = AF_INET6;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  int64_t s = AiwnSocketNew(fam, SOCK_STREAM, IPPROTO_TCP);
  if (s < 0)
    return -1;
#else
  int64_t s = socket(fam, SOCK_STREAM, IPPROTO_TCP);
#endif
#if defined(__FreeBSD__) || defined(__linux__) || defined(__APPLE__)
  int yes = 1;
  // On FreeBSD the port will stay in use for awhile after death,so reuse the
  // address
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
  return s;
}

/*int64_t BigEndianIPAddrByHostname(CNetAddr *addr) {
  int64_t ret = -1;
}*/

// ipv is 4 or 6
CNetAddr *NetAddrNew(char *host, int64_t port, int64_t ipv) {
#ifdef _WIN32
  if (!was_init)
    InitWS2();
#else
  InitSock();
#endif
  int64_t fam;
  if (ipv == 4)
    fam = AF_INET;
  else
    fam = AF_INET6;
  CNetAddr *ret = A_CALLOC(sizeof(CNetAddr), NULL);
  char buf[1024];
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = fam;
  hints.ai_socktype = 0;
  hints.ai_flags = AI_PASSIVE;
  snprintf(buf, sizeof(buf), "%lld", (long long)port);
  if (getaddrinfo(host, buf, &hints, &ret->ai)) {
    A_FREE(ret);
    return NULL;
  }
  return ret;
}

void NetAddrDel(CNetAddr *addr) {
  if (!addr)
    return;
  if (addr->ai)
    freeaddrinfo(addr->ai);
  A_FREE(addr);
}

void NetConnect(int64_t socket, CNetAddr *address) {
  if (!address || !address->ai)
    return;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct io_uring_sqe op = {.opcode = IORING_OP_CONNECT, .fd = socket,
                            .addr = (uintptr_t)address->ai->ai_addr,
                            .off = address->ai->ai_addrlen};
  int result;
  if (AiwnRingOne(&op, &result))
    return;
#endif
  connect(socket, address->ai->ai_addr, address->ai->ai_addrlen);
}

void NetBindIn(int64_t socket, CNetAddr *address) {
  if (!address || !address->ai)
    return;
  bind(socket, address->ai->ai_addr, address->ai->ai_addrlen);
}
void NetListen(int64_t socket, int64_t max) {
  listen(socket, max);
}
int64_t NetAccept(int64_t socket, CNetAddr **addr) {
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct io_uring_sqe op = {.opcode = IORING_OP_ACCEPT, .fd = socket};
  int con;
  if (!AiwnRingOne(&op, &con))
    con = accept(socket, NULL, NULL);
#else
  struct sockaddr sa;
  socklen_t ul = sizeof(sa);
  int64_t con = accept(socket, &sa, &ul);
#endif
  if (addr)
    *addr = NULL;
  /*	if(addr) {
      *addr=A_CALLOC(sizeof(CNetAddr),NULL);
      addr[0]->sa=sa;
    }*/
  return con;
}
void NetClose(int64_t s) {
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
#  ifdef IORING_FEAT_EXT_ARG // Headers with IORING_OP_SHUTDOWN.
  // Even ENOTCONN on a listening or unconnected socket must not leak the fd.
  struct io_uring_sqe ops[2] = {
      {.opcode = IORING_OP_SHUTDOWN, .fd = s, .len = SHUT_RDWR,
       .flags = IOSQE_IO_HARDLINK},
      {.opcode = IORING_OP_CLOSE, .fd = s}};
  int result[2];
  if (AiwnRingRun(ops, 2, result)) {
    if (result[1] == -ECANCELED)
      close(s);
    return;
  }
#  endif
  shutdown(s, SHUT_RDWR);
  close(s);
#elif !(defined(_WIN32) || defined(WIN32))
  // https://stackoverflow.com/questions/48208236/tcp-close-vs-shutdown-in-linux-os
  shutdown(s, SHUT_WR);
  shutdown(s, SHUT_RD);
  close(s);
#else
  closesocket(s);
#endif
}
int64_t NetWrite(int64_t s, char *data, int64_t len) {
  if (len < 0 || !data)
    return -1;
#if defined(_WIN32) || defined(WIN32)
  return send(s, data, len, 0);
#elif AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  return AiwnStreamIO(s, data, len, true);
#else
  return write(s, data, len);
#endif
}
int64_t NetRead(int64_t s, char *data, int64_t len) {
  if (len < 0 || !data)
    return -1;
#if defined(_WIN32) || defined(WIN32)
  return recv(s, data, len, 0);
#elif AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  return AiwnStreamIO(s, data, len, false);
#else
  return read(s, data, len);
#endif
}
static int64_t _PollFor(int64_t _for, int64_t argc, int64_t *argv) {
  int64_t idx, found = -1;
  if (argc <= 0 || !argv)
    return -1;
  /* argc comes from the guest: never size a stack VLA with it. */
  enum { POLL_STACK = 64 };
#if defined(_WIN32) || defined(WIN32)
  /* Win64 SOCKETs are UINT_PTR-sized; struct pollfd.fd would truncate them. */
  WSAPOLLFD poll_stack[POLL_STACK];
  WSAPOLLFD *poll_for = argc <= POLL_STACK ? poll_stack
                                            : malloc(sizeof *poll_for * (size_t)argc);
  if (!poll_for)
    return -1;
  for (idx = 0; idx != argc; idx++) {
    poll_for[idx].fd = (SOCKET)argv[idx];
    poll_for[idx].events = _for;
    poll_for[idx].revents = 0;
  }
  WSAPoll(poll_for, argc, 0);
#else
  // This is a snapshot, not a blocking IORING_OP_POLL_ADD subscription.
  struct pollfd poll_stack[POLL_STACK];
  struct pollfd *poll_for = argc <= POLL_STACK ? poll_stack
                                                : malloc(sizeof *poll_for * (size_t)argc);
  if (!poll_for)
    return -1;
  for (idx = 0; idx != argc; idx++) {
    poll_for[idx].fd = argv[idx];
    poll_for[idx].events = _for;
    poll_for[idx].revents = 0;
  }
  poll(poll_for, argc, 0);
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
int64_t NetPollForRead(int64_t argc, int64_t *argv) {
  return _PollFor(POLLIN, argc, argv);
}
int64_t NetPollForWrite(int64_t argc, int64_t *argv) {
  return _PollFor(POLLOUT, argc, argv);
}
int64_t NetPollForHangup(int64_t argc, int64_t *argv) {
  return _PollFor(POLLHUP, argc, argv);
}

//
// UDP section
//

// http://matrixsust.blogspot.com/2011/10/udp-server-client-in-c.html
int64_t NetUDPSocketNew(int64_t ipv) {
#if defined(_WIN32) || defined(WIN32)
  if (!was_init)
    InitWS2();
#else
  InitSock();
#endif
  int64_t fam;
  if (ipv == 4)
    fam = AF_INET;
  else if (ipv == 6)
    fam = AF_INET6;
  else
    return -1;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  int64_t s = AiwnSocketNew(fam, SOCK_DGRAM, 0);
  if (s < 0)
    return -1;
#else
  int64_t s = socket(fam, SOCK_DGRAM, 0);
#endif
#if defined(_WIN32) || defined(WIN32)
  // https://stackoverflow.com/questions/17227092/how-to-make-send-non-blocking-in-winsock
  u_long mode = 1; // 1 to enable non-blocking socket
  ioctlsocket(s, FIONBIO, &mode);
#endif
#if defined(__FreeBSD__) || defined(__linux__) || defined(__APPLE__)
  int yes = 1;
  // https://stackoverflow.com/questions/15941005/making-recvfrom-function-non-blocking
  struct timeval read_timeout;
  read_timeout.tv_sec = 0;
  read_timeout.tv_usec = 3000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &read_timeout, sizeof read_timeout);
  // On FreeBSD the port will stay in use for awhile after death,so reuse the
  // address
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
  return s;
}

int64_t NetUDPRecvFrom(int64_t s, char *buf, int64_t len, CInAddr **from) {
  if (len < 0 || !buf)
    return -1;
  if (from)
    *from = NULL;
  CInAddr tmp;
  memset(&tmp, 0, sizeof tmp);
  socklen_t alen = sizeof(tmp.u);
  // Preserve the configured 3 ms SO_RCVTIMEO. A queued RECVMSG can wait
  // indefinitely for readiness instead of respecting this socket timeout.
  int64_t r = recvfrom(s, buf, len, 0, &tmp.u.sa, &alen);
  // SO_RCVTIMEO makes timeout the normal path -- never format an address
  // from an uninitialized struct on error/timeout.
  if (r < 0)
    return r;
  tmp.len = alen > (socklen_t)sizeof(tmp.u) ? (socklen_t)sizeof(tmp.u) : alen;
  in_addr_describe(&tmp);
  if (from) {
    *from = A_CALLOC(sizeof(CInAddr), NULL);
    **from = tmp;
  } else
    A_FREE(tmp.address);
  return r;
}

CInAddr *NetUDPAddrNew(char *host, int64_t port, int64_t ipv) {
#if defined(_WIN32) || defined(WIN32)
  if (!was_init)
    InitWS2();
#else
  InitSock();
#endif
  int64_t fam;
  if (ipv == 4)
    fam = AF_INET;
  else if (ipv == 6)
    fam = AF_INET6;
  else
    return NULL;
  if (!host || port < 0 || port > 65535)
    return NULL;
  /* getaddrinfo (unlike gethostbyname) resolves AF_INET6 and is reentrant. */
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = (int)fam;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(host, NULL, &hints, &res) || !res)
    return NULL;
  if (res->ai_addrlen > sizeof(((CInAddr *)0)->u)) {
    freeaddrinfo(res);
    return NULL;
  }
  CInAddr *ret = A_CALLOC(sizeof(CInAddr), NULL);
  memcpy(&ret->u, res->ai_addr, res->ai_addrlen);
  ret->len = (socklen_t)res->ai_addrlen;
  freeaddrinfo(res);
  if (fam == AF_INET6)
    ret->u.in6.sin6_port = htons((uint16_t)port);
  else
    ret->u.in4.sin_port = htons((uint16_t)port);
  ret->port = port;
  ret->address = A_STRDUP(host, NULL);
  return ret;
}

int64_t NetUDPSendTo(int64_t s, char *buf, int64_t len, CInAddr *to) {
  if (len < 0 || !buf || !to)
    return -1;
#if AIWN_USE_IO_URING && AIWN_USE_RING_SOCKETS
  struct iovec vec = {.iov_base = buf, .iov_len = (size_t)len};
  struct msghdr msg = {.msg_name = &to->u, .msg_namelen = to->len,
                       .msg_iov = &vec, .msg_iovlen = 1};
  struct io_uring_sqe op = {.opcode = IORING_OP_SENDMSG, .fd = s,
                            .addr = (uintptr_t)&msg, .len = 1};
  int result;
  if (AiwnRingOne(&op, &result))
    return result;
#endif
  return sendto(s, buf, len, 0, &to->u.sa, to->len);
}

void NetUDPAddrDel(CInAddr *a) {
  if (!a)
    return;
  A_FREE(a->address);
  A_FREE(a);
}
