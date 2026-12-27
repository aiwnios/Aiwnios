// Self-contained Sockets API v2 loopback regression test.
// Verifies NetSetOpt/GetOpt, NetBindIn, NetLocalAddr, NetPeerAddr, NetMux*,
// NetAcceptPeer, NetSendVec, NetPoll, NetShutdown, NetLastError, and NetUDPBind.

U0 TestSocketsV2() {
  I64 srv, cli, acc, rc, opt_v, n;
  CNetAddr *ba, *ca;
  CUDPAddr *loc, *peer = NULL, *peer2;
  CNetMux *mux;
  I64 fds[4], evs[4], uds[4], pfds[1], pevs[1], prevs[1];
  U8 *vbufs[2], rbuf[64], ubuf[64];
  I64 vlens[2];
  I64 us1, us2;
  CUDPAddr *uba1, *uba2, *uloc2, *ufrom = NULL;

  // ---- TCP v2 tests ----
  srv = NetSocketNew;
  if (srv < 0) { "FAIL_SOCK_NEW\n"; ExitAiwnios(1); }
  if (NetSetOpt(srv, NET_OPT_REUSEADDR, 1) < 0) { "FAIL_SETOPT_REUSE\n"; ExitAiwnios(2); }
  opt_v = NetGetOpt(srv, NET_OPT_REUSEADDR);
  if (opt_v <= 0) { "FAIL_GETOPT_REUSE=%d\n", opt_v; ExitAiwnios(3); }

  ba = NetAddrNew("127.0.0.1", 0);
  if (NetBindIn(srv, ba) < 0) { "FAIL_BIND err=%d\n", NetLastError; ExitAiwnios(4); }
  NetAddrDel(ba);
  if (NetListen(srv, 8) < 0) { "FAIL_LISTEN\n"; ExitAiwnios(5); }

  loc = NetLocalAddr(srv);
  if (!loc || loc->port <= 0) { "FAIL_LOCAL_ADDR\n"; ExitAiwnios(6); }

  mux = NetMuxNew;
  if (!mux) { "FAIL_MUX_NEW\n"; ExitAiwnios(7); }
  if (NetMuxAdd(mux, srv, NET_POLLIN, 0xCAFE) < 0) { "FAIL_MUX_ADD\n"; ExitAiwnios(8); }

  cli = NetSocketNew;
  NetSetOpt(cli, NET_OPT_NODELAY, 1);
  ca = NetAddrNew("127.0.0.1", loc->port);
  if (NetConnectTimeout(cli, ca, 3000) < 0) { "FAIL_CONNECT\n"; ExitAiwnios(9); }
  NetAddrDel(ca);
  NetUDPAddrDel(loc);

  n = NetMuxWait(mux, fds, evs, uds, 4, 2000);
  if (n != 1 || fds[0] != srv || uds[0] != 0xCAFE || !(evs[0] & NET_POLLIN)) {
    "FAIL_MUX_WAIT n=%d fd=%d ud=%X ev=%X\n", n, fds[0], uds[0], evs[0];
    ExitAiwnios(10);
  }

  acc = NetAcceptPeer(srv, &peer);
  if (acc < 0 || !peer || peer->port <= 0) { "FAIL_ACCEPT_PEER\n"; ExitAiwnios(11); }
  peer2 = NetPeerAddr(acc);
  if (!peer2 || peer2->port != peer->port) { "FAIL_PEER_ADDR\n"; ExitAiwnios(12); }
  NetUDPAddrDel(peer);
  NetUDPAddrDel(peer2);

  // Scatter/gather write via NetSendVec
  vbufs[0] = "HELLO_"; vlens[0] = 6;
  vbufs[1] = "DOLNET"; vlens[1] = 6;
  rc = NetSendVec(cli, vbufs, vlens, 2);
  if (rc != 12) { "FAIL_SENDVEC rc=%d\n", rc; ExitAiwnios(13); }

  // Timeout-aware NetPoll
  pfds[0] = acc; pevs[0] = NET_POLLIN; prevs[0] = 0;
  rc = NetPoll(pfds, pevs, prevs, 1, 2000);
  if (rc != 1 || !(prevs[0] & NET_POLLIN)) { "FAIL_POLL rc=%d\n", rc; ExitAiwnios(14); }

  MemSet(rbuf, 0, 64);
  rc = NetRead(acc, rbuf, 12);
  if (rc != 12 || StrCmp(rbuf, "HELLO_DOLNET")) { "FAIL_READ rc=%d buf=%s\n", rc, rbuf; ExitAiwnios(15); }

  // Half-close write triggers clean EOF (0) on peer
  if (NetShutdown(cli, NET_SHUT_WR) < 0) { "FAIL_SHUTDOWN\n"; ExitAiwnios(16); }
  rc = NetRead(acc, rbuf, 16);
  if (rc != 0) { "FAIL_EOF rc=%d\n", rc; ExitAiwnios(17); }

  NetMuxDel(mux, srv);
  NetMuxFree(mux);
  NetClose(acc);
  NetClose(cli);
  NetClose(srv);

  // ---- UDP v2 tests (NetUDPBind + loopback roundtrip) ----
  us1 = NetUDPSocketNew;
  us2 = NetUDPSocketNew;
  uba1 = NetUDPAddrNew("127.0.0.1", 0);
  uba2 = NetUDPAddrNew("127.0.0.1", 0);
  if (NetUDPBind(us1, uba1) < 0 || NetUDPBind(us2, uba2) < 0) { "FAIL_UDP_BIND\n"; ExitAiwnios(18); }
  NetUDPAddrDel(uba1);
  NetUDPAddrDel(uba2);

  uloc2 = NetLocalAddr(us2);
  if (!uloc2 || uloc2->port <= 0) { "FAIL_UDP_LOCAL\n"; ExitAiwnios(19); }
  if (NetUDPSendTo(us1, "QUIC_PING", 9, uloc2) != 9) { "FAIL_UDP_SEND\n"; ExitAiwnios(20); }
  NetUDPAddrDel(uloc2);

  MemSet(ubuf, 0, 64);
  rc = NetUDPRecvFrom(us2, ubuf, 63, &ufrom);
  if (rc != 9 || StrCmp(ubuf, "QUIC_PING") || !ufrom || ufrom->port <= 0) {
    "FAIL_UDP_RECV rc=%d buf=%s\n", rc, ubuf;
    ExitAiwnios(21);
  }
  NetUDPAddrDel(ufrom);
  NetClose(us1);
  NetClose(us2);

  "SOCKETS_V2_ALL_PASS\n";
}
TestSocketsV2;
