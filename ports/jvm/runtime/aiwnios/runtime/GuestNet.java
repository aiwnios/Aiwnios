package aiwnios.runtime;

import java.io.IOException;
import java.net.*;
import java.nio.ByteBuffer;
import java.nio.channels.*;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

/** Managed JVM implementation of Aiwnios Net* v2 TCP/UDP/DNS/Poll/Mux host primitives. */
public final class GuestNet {
    private GuestNet() {
    }

    private static final long NET_OK = 0;
    private static final long NET_ERR = -1;
    private static final long NET_EAGAIN = -2;
    private static final long NET_EINVAL = -9;

    private static final long NET_POLLIN = 1;
    private static final long NET_POLLOUT = 2;
    private static final long NET_POLLERR = 4;
    private static final long NET_POLLHUP = 8;
    private static final long NET_POLLNVAL = 16;

    private static final long NET_OPT_NODELAY = 1;
    private static final long NET_OPT_REUSEADDR = 2;
    private static final long NET_OPT_KEEPALIVE = 4;
    private static final long NET_OPT_NONBLOCK = 5;
    private static final long NET_OPT_RCVTIMEO_MS = 6;
    private static final long NET_OPT_RCVBUF = 8;
    private static final long NET_OPT_SNDBUF = 9;

    private static final ThreadLocal<Long> LAST_ERR = ThreadLocal.withInitial(() -> NET_OK);
    private static final AtomicLong NEXT_HANDLE = new AtomicLong(100);
    private static final ConcurrentHashMap<Long, InetSocketAddress> ADDRS = new ConcurrentHashMap<>();
    private static final ConcurrentHashMap<Long, SocketEntry> SOCKETS = new ConcurrentHashMap<>();
    private static final ConcurrentHashMap<Long, MuxEntry> MUXES = new ConcurrentHashMap<>();

    private static final class SocketEntry {
        final int ipv;
        final boolean udp;
        SocketChannel tcp;
        ServerSocketChannel server;
        DatagramSocket udpSock;
        InetSocketAddress boundAddr;
        boolean reuseAddr = true;
        boolean noDelay;
        boolean keepAlive;
        boolean nonBlock;
        int rcvTimeoutMs;
        boolean closed;

        SocketEntry(int ipv, boolean udp) {
            this.ipv = ipv;
            this.udp = udp;
        }
    }

    private static final class MuxItem {
        long fd;
        long events;
        long udata;

        MuxItem(long fd, long events, long udata) {
            this.fd = fd;
            this.events = events;
            this.udata = udata;
        }
    }

    private static final class MuxEntry {
        final List<MuxItem> items = new ArrayList<>();
    }

    private static long setErr(long code) {
        LAST_ERR.set(code);
        return code;
    }

    public static long lastError() {
        return LAST_ERR.get();
    }

    private static String readCString(long ptr) {
        if (ptr == 0)
            return null;
        var heap = DataHeap.currentOwner();
        var view = heap.viewTail(ptr);
        int limit = (int) Math.min(view.byteSize(), 4096);
        byte[] buf = new byte[limit];
        int len = 0;
        while (len < limit) {
            byte b = (byte) heap.load(ptr + len, 1);
            if (b == 0)
                break;
            buf[len++] = b;
        }
        return new String(buf, 0, len, StandardCharsets.UTF_8);
    }

    private static InetAddress resolveAddress(String host, int ipv) throws UnknownHostException {
        if (host == null || host.isEmpty()) {
            return ipv == 6 ? InetAddress.getByName("::") : InetAddress.getByName("0.0.0.0");
        }
        InetAddress[] all = InetAddress.getAllByName(host);
        for (InetAddress a : all) {
            if (ipv == 4 && a instanceof Inet4Address)
                return a;
            if (ipv == 6 && a instanceof Inet6Address)
                return a;
        }
        return all[0];
    }

    private static long allocInAddr(InetSocketAddress sa) {
        if (sa == null)
            return 0;
        long id = NEXT_HANDLE.getAndIncrement();
        ADDRS.put(id, sa);
        return id;
    }

    public static long ip4ByHost(long hostPtr) {
        try {
            String host = readCString(hostPtr);
            if (host == null)
                return 0;
            InetAddress addr = resolveAddress(host, 4);
            byte[] b = addr.getAddress();
            if (b.length != 4)
                return 0;
            return ((b[0] & 0xffL)) | ((b[1] & 0xffL) << 8) | ((b[2] & 0xffL) << 16) | ((b[3] & 0xffL) << 24);
        } catch (Exception e) {
            return 0;
        }
    }

    public static long addrNew(long hostPtr, long port, long ipv) {
        if (ipv != 4 && ipv != 6)
            return 0;
        try {
            String host = readCString(hostPtr);
            InetAddress inet = resolveAddress(host, (int) ipv);
            return allocInAddr(new InetSocketAddress(inet, (int) port));
        } catch (Exception e) {
            return 0;
        }
    }

    public static void addrDel(long addr) {
        if (addr != 0)
            ADDRS.remove(addr);
    }

    public static long socketNew(long ipv) {
        if (ipv != 4 && ipv != 6)
            return setErr(NET_EINVAL);
        long id = NEXT_HANDLE.getAndIncrement();
        SOCKETS.put(id, new SocketEntry((int) ipv, false));
        return id;
    }

    public static long bindIn(long sockId, long addrId) {
        SocketEntry e = SOCKETS.get(sockId);
        InetSocketAddress sa = ADDRS.get(addrId);
        if (e == null || sa == null)
            return setErr(NET_EINVAL);
        try {
            if (e.udp) {
                if (e.udpSock != null)
                    e.udpSock.close();
                DatagramSocket ds = new DatagramSocket(null);
                ds.setReuseAddress(e.reuseAddr);
                ds.setSoTimeout(3);
                ds.bind(sa);
                e.udpSock = ds;
                e.boundAddr = (InetSocketAddress) ds.getLocalSocketAddress();
            } else {
                ServerSocketChannel ssc = ServerSocketChannel.open();
                ssc.setOption(StandardSocketOptions.SO_REUSEADDR, e.reuseAddr);
                ssc.bind(sa);
                e.server = ssc;
                e.boundAddr = (InetSocketAddress) ssc.getLocalAddress();
            }
            return setErr(NET_OK);
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long listen(long sockId, long max) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.udp)
            return setErr(NET_EINVAL);
        try {
            if (e.server == null) {
                ServerSocketChannel ssc = ServerSocketChannel.open();
                ssc.setOption(StandardSocketOptions.SO_REUSEADDR, e.reuseAddr);
                ssc.bind(
                        e.boundAddr != null ? e.boundAddr : new InetSocketAddress(0), (int) Math.max(1, max));
                e.server = ssc;
                e.boundAddr = (InetSocketAddress) ssc.getLocalAddress();
            }
            return setErr(NET_OK);
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long acceptPeer(long sockId, long peerOutPtr) {
        if (peerOutPtr != 0)
            DataHeap.currentOwner().store(peerOutPtr, 0L, 8);
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.server == null)
            return setErr(NET_EINVAL);
        try {
            SocketChannel client = e.server.accept();
            if (client == null)
                return setErr(NET_EAGAIN);
            if (peerOutPtr != 0) {
                SocketAddress ra = client.getRemoteAddress();
                if (ra instanceof InetSocketAddress isa)
                    DataHeap.currentOwner().store(peerOutPtr, allocInAddr(isa), 8);
            }
            long cid = NEXT_HANDLE.getAndIncrement();
            SocketEntry ce = new SocketEntry(e.ipv, false);
            ce.tcp = client;
            SOCKETS.put(cid, ce);
            setErr(NET_OK);
            return cid;
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long accept(long sockId, long addrOutPtr) {
        if (addrOutPtr != 0)
            DataHeap.currentOwner().store(addrOutPtr, 0L, 8);
        return acceptPeer(sockId, 0);
    }

    public static long connectTimeout(long sockId, long addrId, long timeoutMs) {
        SocketEntry e = SOCKETS.get(sockId);
        InetSocketAddress sa = ADDRS.get(addrId);
        if (e == null || sa == null || e.udp)
            return setErr(NET_EINVAL);
        try {
            SocketChannel sc = SocketChannel.open();
            sc.setOption(StandardSocketOptions.SO_REUSEADDR, e.reuseAddr);
            if (e.noDelay)
                sc.setOption(StandardSocketOptions.TCP_NODELAY, true);
            if (e.keepAlive)
                sc.setOption(StandardSocketOptions.SO_KEEPALIVE, true);
            if (timeoutMs > 0) {
                sc.socket().connect(sa, (int) Math.min(timeoutMs, Integer.MAX_VALUE));
            } else {
                sc.connect(sa);
            }
            if (e.nonBlock)
                sc.configureBlocking(false);
            e.tcp = sc;
            return setErr(NET_OK);
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long connect(long sockId, long addrId) {
        return connectTimeout(sockId, addrId, 0);
    }

    public static long read(long sockId, long dataPtr, long len) {
        if (len < 0 || dataPtr == 0)
            return setErr(NET_EINVAL);
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.tcp == null)
            return setErr(NET_EINVAL);
        if (len == 0)
            return 0;
        int n = (int) Math.min(len, 1 << 20);
        ByteBuffer buf = ByteBuffer.allocate(n);
        try {
            int r = e.tcp.read(buf);
            if (r < 0)
                return 0;
            if (r == 0 && e.nonBlock)
                return setErr(NET_EAGAIN);
            var heap = DataHeap.currentOwner();
            byte[] arr = buf.array();
            for (int i = 0; i < r; i++)
                heap.store(dataPtr + i, arr[i] & 0xffL, 1);
            setErr(NET_OK);
            return r;
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long write(long sockId, long dataPtr, long len) {
        if (len < 0 || dataPtr == 0)
            return setErr(NET_EINVAL);
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.tcp == null)
            return setErr(NET_EINVAL);
        if (len == 0)
            return 0;
        int n = (int) Math.min(len, 1 << 20);
        byte[] arr = new byte[n];
        var heap = DataHeap.currentOwner();
        for (int i = 0; i < n; i++)
            arr[i] = (byte) heap.load(dataPtr + i, 1);
        try {
            int w = e.tcp.write(ByteBuffer.wrap(arr));
            if (w == 0 && e.nonBlock)
                return setErr(NET_EAGAIN);
            setErr(NET_OK);
            return w;
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long sendVec(long sockId, long bufsPtr, long lensPtr, long count) {
        if (bufsPtr == 0 || lensPtr == 0 || count <= 0)
            return setErr(NET_EINVAL);
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.tcp == null)
            return setErr(NET_EINVAL);
        var heap = DataHeap.currentOwner();
        int n = (int) Math.min(count, 256);
        ByteBuffer[] bbs = new ByteBuffer[n];
        for (int i = 0; i < n; i++) {
            long bp = heap.load(bufsPtr + 8L * i, 8);
            long bl = heap.load(lensPtr + 8L * i, 8);
            if (bl < 0 || (bp == 0 && bl > 0))
                return setErr(NET_EINVAL);
            int sz = (int) Math.min(bl, 1 << 20);
            byte[] arr = new byte[sz];
            for (int j = 0; j < sz; j++)
                arr[j] = (byte) heap.load(bp + j, 1);
            bbs[i] = ByteBuffer.wrap(arr);
        }
        try {
            long w = e.tcp.write(bbs);
            setErr(NET_OK);
            return w;
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long shutdown(long sockId, long how) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null)
            return setErr(NET_EINVAL);
        if (how == 2)
            e.closed = true;
        if (e.tcp != null) {
            try {
                if (how == 0 || how == 2)
                    e.tcp.shutdownInput();
                if (how == 1 || how == 2)
                    e.tcp.shutdownOutput();
            } catch (IOException ex) {
                return setErr(NET_ERR);
            }
        }
        return setErr(NET_OK);
    }

    public static void close(long sockId) {
        SocketEntry e = SOCKETS.remove(sockId);
        if (e == null)
            return;
        e.closed = true;
        if (e.tcp != null) {
            try {
                e.tcp.close();
            } catch (IOException ignored) {
            }
        }
        if (e.server != null) {
            try {
                e.server.close();
            } catch (IOException ignored) {
            }
        }
        if (e.udpSock != null) {
            e.udpSock.close();
        }
    }

    public static long setOpt(long sockId, long opt, long val) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null)
            return setErr(NET_EINVAL);
        try {
            if (opt == NET_OPT_NODELAY) {
                e.noDelay = val != 0;
                if (e.tcp != null)
                    e.tcp.setOption(StandardSocketOptions.TCP_NODELAY, e.noDelay);
            } else if (opt == NET_OPT_REUSEADDR) {
                e.reuseAddr = val != 0;
                if (e.tcp != null)
                    e.tcp.setOption(StandardSocketOptions.SO_REUSEADDR, e.reuseAddr);
                if (e.server != null)
                    e.server.setOption(StandardSocketOptions.SO_REUSEADDR, e.reuseAddr);
                if (e.udpSock != null)
                    e.udpSock.setReuseAddress(e.reuseAddr);
            } else if (opt == NET_OPT_KEEPALIVE) {
                e.keepAlive = val != 0;
                if (e.tcp != null)
                    e.tcp.setOption(StandardSocketOptions.SO_KEEPALIVE, e.keepAlive);
            } else if (opt == NET_OPT_NONBLOCK) {
                e.nonBlock = val != 0;
                if (e.tcp != null)
                    e.tcp.configureBlocking(!e.nonBlock);
                if (e.server != null)
                    e.server.configureBlocking(!e.nonBlock);
            } else if (opt == NET_OPT_RCVTIMEO_MS) {
                e.rcvTimeoutMs = (int) Math.max(0, val);
                if (e.udpSock != null)
                    e.udpSock.setSoTimeout(e.rcvTimeoutMs);
            } else if (opt == NET_OPT_RCVBUF) {
                if (e.tcp != null)
                    e.tcp.setOption(StandardSocketOptions.SO_RCVBUF, (int) val);
            } else if (opt == NET_OPT_SNDBUF) {
                if (e.tcp != null)
                    e.tcp.setOption(StandardSocketOptions.SO_SNDBUF, (int) val);
            }
            return setErr(NET_OK);
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long getOpt(long sockId, long opt) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null)
            return setErr(NET_EINVAL);
        if (opt == NET_OPT_NODELAY)
            return e.noDelay ? 1 : 0;
        if (opt == NET_OPT_REUSEADDR)
            return e.reuseAddr ? 1 : 0;
        if (opt == NET_OPT_KEEPALIVE)
            return e.keepAlive ? 1 : 0;
        if (opt == NET_OPT_NONBLOCK)
            return e.nonBlock ? 1 : 0;
        if (opt == NET_OPT_RCVTIMEO_MS)
            return e.rcvTimeoutMs;
        return 0;
    }

    public static long localAddr(long sockId) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null)
            return 0;
        try {
            if (e.server != null && e.server.getLocalAddress() instanceof InetSocketAddress isa)
                return allocInAddr(isa);
            if (e.tcp != null && e.tcp.getLocalAddress() instanceof InetSocketAddress isa)
                return allocInAddr(isa);
            if (e.udpSock != null && e.udpSock.getLocalSocketAddress() instanceof InetSocketAddress isa)
                return allocInAddr(isa);
        } catch (IOException ignored) {
        }
        return allocInAddr(e.boundAddr);
    }

    public static long peerAddr(long sockId) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.tcp == null)
            return 0;
        try {
            if (e.tcp.getRemoteAddress() instanceof InetSocketAddress isa)
                return allocInAddr(isa);
        } catch (IOException ignored) {
        }
        return 0;
    }

    private static long probeReady(SocketEntry e, long wantEvents) {
        if (e == null)
            return NET_POLLNVAL;
        if (e.closed)
            return NET_POLLHUP;
        long rev = 0;
        if (e.tcp != null && e.tcp.isOpen()) {
            try (Selector sel = Selector.open()) {
                boolean wasBlocking = e.tcp.isBlocking();
                e.tcp.configureBlocking(false);
                try {
                    int ops = 0;
                    if ((wantEvents & NET_POLLIN) != 0)
                        ops |= SelectionKey.OP_READ;
                    if ((wantEvents & NET_POLLOUT) != 0)
                        ops |= SelectionKey.OP_WRITE;
                    if (ops != 0) {
                        SelectionKey k = e.tcp.register(sel, ops);
                        if (sel.selectNow() > 0) {
                            if (k.isReadable())
                                rev |= NET_POLLIN;
                            if (k.isWritable())
                                rev |= NET_POLLOUT;
                        }
                    }
                } finally {
                    e.tcp.configureBlocking(wasBlocking);
                }
            } catch (IOException ex) {
                rev |= NET_POLLERR;
            }
        } else if (e.server != null && e.server.isOpen() && (wantEvents & NET_POLLIN) != 0) {
            try (Selector sel = Selector.open()) {
                boolean wasBlocking = e.server.isBlocking();
                e.server.configureBlocking(false);
                try {
                    e.server.register(sel, SelectionKey.OP_ACCEPT);
                    if (sel.selectNow() > 0)
                        rev |= NET_POLLIN;
                } finally {
                    e.server.configureBlocking(wasBlocking);
                }
            } catch (IOException ex) {
                rev |= NET_POLLERR;
            }
        }
        return rev;
    }

    public static long netPoll(long fdsPtr, long eventsPtr, long reventsPtr, long count, long timeoutMs) {
        if (count < 0 || (count > 0 && (fdsPtr == 0 || eventsPtr == 0 || reventsPtr == 0)))
            return setErr(NET_EINVAL);
        int n = (int) Math.min(count, 1024);
        var heap = DataHeap.currentOwner();
        long deadline = timeoutMs > 0 ? System.currentTimeMillis() + timeoutMs : 0;
        while (true) {
            int ready = 0;
            for (int i = 0; i < n; i++) {
                long sid = heap.load(fdsPtr + 8L * i, 8);
                long ev = heap.load(eventsPtr + 8L * i, 8);
                long rev = probeReady(SOCKETS.get(sid), ev);
                heap.store(reventsPtr + 8L * i, rev, 8);
                if (rev != 0)
                    ready++;
            }
            if (ready > 0 || timeoutMs == 0)
                return ready;
            if (timeoutMs > 0 && System.currentTimeMillis() >= deadline)
                return 0;
            try {
                Thread.sleep(2);
            } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
                return 0;
            }
        }
    }

    public static long muxNew() {
        long id = NEXT_HANDLE.getAndIncrement();
        MUXES.put(id, new MuxEntry());
        return id;
    }

    public static long muxAdd(long muxId, long fd, long events, long udata) {
        MuxEntry m = MUXES.get(muxId);
        if (m == null)
            return setErr(NET_EINVAL);
        synchronized (m) {
            for (MuxItem it : m.items) {
                if (it.fd == fd) {
                    it.events = events;
                    it.udata = udata;
                    return NET_OK;
                }
            }
            m.items.add(new MuxItem(fd, events, udata));
        }
        return NET_OK;
    }

    public static long muxMod(long muxId, long fd, long events, long udata) {
        return muxAdd(muxId, fd, events, udata);
    }

    public static long muxDel(long muxId, long fd) {
        MuxEntry m = MUXES.get(muxId);
        if (m == null)
            return setErr(NET_EINVAL);
        synchronized (m) {
            m.items.removeIf(it -> it.fd == fd);
        }
        return NET_OK;
    }

    public static long muxWait(long muxId, long fdsOut, long evOut, long udOut, long maxEv, long timeoutMs) {
        MuxEntry m = MUXES.get(muxId);
        if (m == null || fdsOut == 0 || evOut == 0 || maxEv <= 0)
            return setErr(NET_EINVAL);
        var heap = DataHeap.currentOwner();
        long deadline = timeoutMs > 0 ? System.currentTimeMillis() + timeoutMs : 0;
        while (true) {
            int out = 0;
            synchronized (m) {
                for (MuxItem it : m.items) {
                    if (out >= maxEv)
                        break;
                    long rev = probeReady(SOCKETS.get(it.fd), it.events);
                    if (rev != 0) {
                        heap.store(fdsOut + 8L * out, it.fd, 8);
                        heap.store(evOut + 8L * out, rev, 8);
                        if (udOut != 0)
                            heap.store(udOut + 8L * out, it.udata, 8);
                        out++;
                    }
                }
            }
            if (out > 0 || timeoutMs == 0)
                return out;
            if (timeoutMs > 0 && System.currentTimeMillis() >= deadline)
                return 0;
            try {
                Thread.sleep(2);
            } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
                return 0;
            }
        }
    }

    public static void muxFree(long muxId) {
        MUXES.remove(muxId);
    }

    private static long poll(int mode, long argc, long argvPtr) {
        if (argc <= 0 || argvPtr == 0)
            return -1;
        var heap = DataHeap.currentOwner();
        int count = (int) Math.min(argc, 1024);
        for (int i = 0; i < count; i++) {
            long sid = heap.load(argvPtr + 8L * i, 8);
            SocketEntry e = SOCKETS.get(sid);
            if (e == null) {
                if (mode == 2)
                    return i;
                continue;
            }
            if (mode == 2) {
                if (e.closed || (e.tcp != null && !e.tcp.isOpen()))
                    return i;
                continue;
            }
            long want = (mode == 0) ? NET_POLLIN : NET_POLLOUT;
            if ((probeReady(e, want) & want) != 0)
                return i;
        }
        return -1;
    }

    public static long pollForRead(long argc, long argvPtr) {
        return poll(0, argc, argvPtr);
    }

    public static long pollForWrite(long argc, long argvPtr) {
        return poll(1, argc, argvPtr);
    }

    public static long pollForHangup(long argc, long argvPtr) {
        return poll(2, argc, argvPtr);
    }

    public static long udpSocketNew(long ipv) {
        if (ipv != 4 && ipv != 6)
            return setErr(NET_EINVAL);
        try {
            DatagramSocket ds = new DatagramSocket(null);
            ds.setReuseAddress(true);
            ds.setSoTimeout(3);
            long id = NEXT_HANDLE.getAndIncrement();
            SocketEntry e = new SocketEntry((int) ipv, true);
            e.udpSock = ds;
            SOCKETS.put(id, e);
            return id;
        } catch (SocketException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long udpBind(long sockId, long addrId) {
        return bindIn(sockId, addrId);
    }

    public static long udpAddrNew(long hostPtr, long port, long ipv) {
        return addrNew(hostPtr, port, ipv);
    }

    public static void udpAddrDel(long addr) {
        addrDel(addr);
    }

    public static long udpSendTo(long sockId, long bufPtr, long len, long toAddr) {
        if (len < 0 || bufPtr == 0 || toAddr == 0)
            return setErr(NET_EINVAL);
        SocketEntry e = SOCKETS.get(sockId);
        InetSocketAddress dst = ADDRS.get(toAddr);
        if (e == null || e.udpSock == null || dst == null)
            return setErr(NET_EINVAL);
        int n = (int) Math.min(len, 65507);
        byte[] arr = new byte[n];
        var heap = DataHeap.currentOwner();
        for (int i = 0; i < n; i++)
            arr[i] = (byte) heap.load(bufPtr + i, 1);
        try {
            e.udpSock.send(new DatagramPacket(arr, n, dst));
            setErr(NET_OK);
            return n;
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }

    public static long udpRecvFrom(long sockId, long bufPtr, long len, long fromOutPtr) {
        if (len < 0 || bufPtr == 0)
            return setErr(NET_EINVAL);
        if (fromOutPtr != 0)
            DataHeap.currentOwner().store(fromOutPtr, 0L, 8);
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.udpSock == null)
            return setErr(NET_EINVAL);
        int n = (int) Math.min(len, 65507);
        byte[] arr = new byte[n];
        DatagramPacket pkt = new DatagramPacket(arr, n);
        try {
            e.udpSock.receive(pkt);
            int r = pkt.getLength();
            var heap = DataHeap.currentOwner();
            for (int i = 0; i < r; i++)
                heap.store(bufPtr + i, arr[i] & 0xffL, 1);
            if (fromOutPtr != 0) {
                heap.store(fromOutPtr, allocInAddr((InetSocketAddress) pkt.getSocketAddress()), 8);
            }
            setErr(NET_OK);
            return r;
        } catch (SocketTimeoutException timeout) {
            return setErr(NET_EAGAIN);
        } catch (IOException ex) {
            return setErr(NET_ERR);
        }
    }
}
