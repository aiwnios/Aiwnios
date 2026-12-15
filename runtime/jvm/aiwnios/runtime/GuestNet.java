package aiwnios.runtime;

import java.io.IOException;
import java.net.*;
import java.nio.ByteBuffer;
import java.nio.channels.*;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

/** Managed JVM implementation of Aiwnios Net* TCP/UDP/DNS/Poll host primitives. */
public final class GuestNet {
    private GuestNet() {
    }

    private static final AtomicLong NEXT_HANDLE = new AtomicLong(100);
    private static final ConcurrentHashMap<Long, InetSocketAddress> ADDRS = new ConcurrentHashMap<>();
    private static final ConcurrentHashMap<Long, SocketEntry> SOCKETS = new ConcurrentHashMap<>();

    private static final class SocketEntry {
        final int ipv;
        final boolean udp;
        SocketChannel tcp;
        ServerSocketChannel server;
        DatagramSocket udpSock;
        InetSocketAddress boundAddr;
        boolean closed;

        SocketEntry(int ipv, boolean udp) {
            this.ipv = ipv;
            this.udp = udp;
        }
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
            long id = NEXT_HANDLE.getAndIncrement();
            ADDRS.put(id, new InetSocketAddress(inet, (int) port));
            return id;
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
            return -1;
        long id = NEXT_HANDLE.getAndIncrement();
        SOCKETS.put(id, new SocketEntry((int) ipv, false));
        return id;
    }

    public static void bindIn(long sockId, long addrId) {
        SocketEntry e = SOCKETS.get(sockId);
        InetSocketAddress sa = ADDRS.get(addrId);
        if (e == null || sa == null)
            return;
        try {
            if (e.udp) {
                if (e.udpSock != null)
                    e.udpSock.close();
                DatagramSocket ds = new DatagramSocket(null);
                ds.setReuseAddress(true);
                ds.setSoTimeout(3);
                ds.bind(sa);
                e.udpSock = ds;
                e.boundAddr = (InetSocketAddress) ds.getLocalSocketAddress();
            } else {
                e.boundAddr = sa;
                ServerSocketChannel ssc = ServerSocketChannel.open();
                ssc.setOption(StandardSocketOptions.SO_REUSEADDR, true);
                ssc.bind(sa);
                e.server = ssc;
            }
        } catch (IOException ignored) {
        }
    }

    public static void listen(long sockId, long max) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.udp)
            return;
        try {
            if (e.server == null) {
                ServerSocketChannel ssc = ServerSocketChannel.open();
                ssc.setOption(StandardSocketOptions.SO_REUSEADDR, true);
                ssc.bind(
                        e.boundAddr != null ? e.boundAddr : new InetSocketAddress(0), (int) Math.max(1, max));
                e.server = ssc;
            }
        } catch (IOException ignored) {
        }
    }

    public static long accept(long sockId, long addrOutPtr) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.server == null)
            return -1;
        try {
            SocketChannel client = e.server.accept();
            if (client == null)
                return -1;
            if (addrOutPtr != 0)
                DataHeap.currentOwner().store(addrOutPtr, 0L, 8);
            long cid = NEXT_HANDLE.getAndIncrement();
            SocketEntry ce = new SocketEntry(e.ipv, false);
            ce.tcp = client;
            SOCKETS.put(cid, ce);
            return cid;
        } catch (IOException ex) {
            return -1;
        }
    }

    public static void connect(long sockId, long addrId) {
        SocketEntry e = SOCKETS.get(sockId);
        InetSocketAddress sa = ADDRS.get(addrId);
        if (e == null || sa == null || e.udp)
            return;
        try {
            SocketChannel sc = SocketChannel.open();
            sc.setOption(StandardSocketOptions.SO_REUSEADDR, true);
            sc.connect(sa);
            e.tcp = sc;
        } catch (IOException ignored) {
        }
    }

    public static long read(long sockId, long dataPtr, long len) {
        if (len < 0 || dataPtr == 0)
            return -1;
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.tcp == null)
            return -1;
        if (len == 0)
            return 0;
        int n = (int) Math.min(len, 1 << 20);
        ByteBuffer buf = ByteBuffer.allocate(n);
        try {
            int r = e.tcp.read(buf);
            if (r < 0)
                return 0;
            var heap = DataHeap.currentOwner();
            byte[] arr = buf.array();
            for (int i = 0; i < r; i++)
                heap.store(dataPtr + i, arr[i] & 0xffL, 1);
            return r;
        } catch (IOException ex) {
            return -1;
        }
    }

    public static long write(long sockId, long dataPtr, long len) {
        if (len < 0 || dataPtr == 0)
            return -1;
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.tcp == null)
            return -1;
        if (len == 0)
            return 0;
        int n = (int) Math.min(len, 1 << 20);
        byte[] arr = new byte[n];
        var heap = DataHeap.currentOwner();
        for (int i = 0; i < n; i++)
            arr[i] = (byte) heap.load(dataPtr + i, 1);
        try {
            return e.tcp.write(ByteBuffer.wrap(arr));
        } catch (IOException ex) {
            return -1;
        }
    }

    public static void shutdown(long sockId) {
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null)
            return;
        e.closed = true;
        if (e.tcp != null) {
            try {
                e.tcp.shutdownOutput();
            } catch (IOException ignored) {
            }
            try {
                e.tcp.shutdownInput();
            } catch (IOException ignored) {
            }
        }
    }

    public static void close(long sockId) {
        SocketEntry e = SOCKETS.remove(sockId);
        if (e == null)
            return;
        e.closed = true;
        if (e.tcp != null) {
            try {
                e.tcp.shutdownOutput();
            } catch (IOException ignored) {
            }
            try {
                e.tcp.shutdownInput();
            } catch (IOException ignored) {
            }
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
            if (e.tcp != null && e.tcp.isOpen()) {
                try (Selector sel = Selector.open()) {
                    boolean wasBlocking = e.tcp.isBlocking();
                    e.tcp.configureBlocking(false);
                    try {
                        int ops = (mode == 0) ? SelectionKey.OP_READ : SelectionKey.OP_WRITE;
                        e.tcp.register(sel, ops);
                        if (sel.selectNow() > 0)
                            return i;
                    } finally {
                        e.tcp.configureBlocking(wasBlocking);
                    }
                } catch (IOException ignored) {
                }
            } else if (e.server != null && e.server.isOpen() && mode == 0) {
                try (Selector sel = Selector.open()) {
                    boolean wasBlocking = e.server.isBlocking();
                    e.server.configureBlocking(false);
                    try {
                        e.server.register(sel, SelectionKey.OP_ACCEPT);
                        if (sel.selectNow() > 0)
                            return i;
                    } finally {
                        e.server.configureBlocking(wasBlocking);
                    }
                } catch (IOException ignored) {
                }
            }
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
            return -1;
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
            return -1;
        }
    }

    public static long udpAddrNew(long hostPtr, long port, long ipv) {
        return addrNew(hostPtr, port, ipv);
    }

    public static void udpAddrDel(long addr) {
        addrDel(addr);
    }

    public static void udpSendTo(long sockId, long bufPtr, long len, long toAddr) {
        if (len < 0 || bufPtr == 0 || toAddr == 0)
            return;
        SocketEntry e = SOCKETS.get(sockId);
        InetSocketAddress dst = ADDRS.get(toAddr);
        if (e == null || e.udpSock == null || dst == null)
            return;
        int n = (int) Math.min(len, 65507);
        byte[] arr = new byte[n];
        var heap = DataHeap.currentOwner();
        for (int i = 0; i < n; i++)
            arr[i] = (byte) heap.load(bufPtr + i, 1);
        try {
            e.udpSock.send(new DatagramPacket(arr, n, dst));
        } catch (IOException ignored) {
        }
    }

    public static long udpRecvFrom(long sockId, long bufPtr, long len, long fromOutPtr) {
        if (len < 0 || bufPtr == 0)
            return -1;
        if (fromOutPtr != 0)
            DataHeap.currentOwner().store(fromOutPtr, 0L, 8);
        SocketEntry e = SOCKETS.get(sockId);
        if (e == null || e.udpSock == null)
            return -1;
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
                long fromId = NEXT_HANDLE.getAndIncrement();
                ADDRS.put(fromId, (InetSocketAddress) pkt.getSocketAddress());
                heap.store(fromOutPtr, fromId, 8);
            }
            return r;
        } catch (SocketTimeoutException timeout) {
            return -1;
        } catch (IOException ex) {
            return -1;
        }
    }
}
