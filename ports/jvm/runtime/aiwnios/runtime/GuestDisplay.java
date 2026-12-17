package aiwnios.runtime;

import air.runtime.NativeCalls;

import java.awt.image.BufferedImage;
import java.awt.image.DataBufferInt;
import java.lang.foreign.MemorySegment;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Objects;

/**
 * Java host for the 640x480 indexed display and event
 * handoff. The guest thread presents frames and drains input. Host UI threads
 * can take RGB snapshots and post events, but never execute guest code.
 */
public final class GuestDisplay implements AutoCloseable {
    public static final int WIDTH = 640, HEIGHT = 480;
    public static final long KEY_UP = 1L << 8, SHIFT = 1L << 9, CTRL = 1L << 10, ALT = 1L << 11,
                             CAPS = 1L << 12, NUM = 1L << 13, NO_SHIFT = 1L << 30;

    private static final ThreadLocal<GuestDisplay> ACTIVE = new ThreadLocal<>();
    private final DataHeap owner;
    private final ArrayDeque<Input> pending = new ArrayDeque<>();
    private final Map<Long, MemorySegment> staticSources = new LinkedHashMap<>();
    private final int inputCapacity;
    private final byte[] indices = new byte[WIDTH * HEIGHT];
    private final MemorySegment indexSegment = MemorySegment.ofArray(indices);
    private final int[] palette = new int[256], rgb = new int[WIDTH * HEIGHT];
    private final MouseTransport mouse = new MouseTransport();
    private int scopes;
    private boolean draining;
    private long keyboard, pointer, frames;
    private boolean open, closed, captured;

    private record Input(boolean key, long[] words) {}

    /** Use the owner of the actual guest allocations that will be displayed. */
    public GuestDisplay(DataHeap owner, int inputCapacity) {
        this.owner = Objects.requireNonNull(owner);
        if (inputCapacity < 1 || inputCapacity > 65536)
            throw new IllegalArgumentException("Invalid input capacity");
        this.inputCapacity = inputCapacity;
        // SDL_CreateRGBSurface initialises an indexed surface with an opaque white palette.
        Arrays.fill(palette, 0xffffff);
    }

    /** Bind imports on the current guest thread (must already own guest memory). */
    public synchronized Scope enter() {
        checkOpen();
        if (ACTIVE.get() != null || DataHeap.currentOwner() != owner)
            throw new IllegalStateException("Display must bind to its active guest data heap once");
        scopes++;
        var scope = new Scope(this);
        ACTIVE.set(this);
        return scope;
    }

    public static final class Scope implements AutoCloseable {
        private final GuestDisplay display;

        private Scope(GuestDisplay display) {
            this.display = display;
        }

        @Override
        public void close() {
            synchronized (display) {
                if (ACTIVE.get() != display)
                    throw new IllegalStateException("Not the current display scope");
                ACTIVE.remove();
                display.scopes--;
            }
        }
    }

    private static GuestDisplay current() {
        var d = ACTIVE.get();
        if (d == null || DataHeap.currentOwner() != d.owner)
            throw new IllegalStateException("No display for the live guest heap");
        return d;
    }

    private void checkOpen() {
        if (closed)
            throw new IllegalStateException("Display closed");
    }

    /** Register a bounded live off-heap static framebuffer outside DataHeap. */
    public synchronized AutoCloseable registerFramebuffer(MemorySegment segment) {
        checkOpen();
        if (!segment.isNative() || !segment.scope().isAlive() || segment.byteSize() == 0
                || segment.address() == 0)
            throw new IllegalArgumentException("Expected a live native framebuffer");
        long base = segment.address();
        for (var item : staticSources.entrySet())
            if (Long.compareUnsigned(base - item.getKey(), item.getValue().byteSize()) < 0
                    || Long.compareUnsigned(item.getKey() - base, segment.byteSize()) < 0)
                throw new IllegalArgumentException("Overlapping static framebuffers");
        staticSources.put(base, segment);
        return () -> {
            synchronized (this) {
                staticSources.remove(base, segment);
            }
        };
    }

    private DataHeap.View source(long address) {
        var fromHeap = owner.viewTail(address);
        if (fromHeap != null)
            return fromHeap;
        for (var item : staticSources.entrySet()) {
            long offset = address - item.getKey();
            if (Long.compareUnsigned(offset, item.getValue().byteSize()) < 0)
                return owner.view(item.getValue().asSlice(offset));
        }
        throw new IllegalArgumentException("Not a live guest framebuffer");
    }

    /** HolyC DrawWindowNew: make the off-screen surface ready. */
    public static void drawWindowNew() {
        current().openSurface();
    }

    private synchronized void openSurface() {
        checkOpen();
        if (open)
            return;
        open = true;
        Arrays.fill(rgb, palette[0]);
    }

    /** HolyC UpdateScreen: synchronous guest framebuffer snapshot. */
    public static void updateScreen(long address, long width, long height, long pitch) {
        current().update(address, width, height, pitch);
    }

    private synchronized void update(long address, long width, long height, long pitch) {
        checkOpen();
        if (!open || address == 0)
            return;
        int w = width < 0 || width > WIDTH ? WIDTH : (int) width;
        int h = height < 0 || height > HEIGHT ? HEIGHT : (int) height;
        if (pitch < w)
            return;
        if (w != 0 && h != 0) {
            long needed = Math.addExact(Math.multiplyExact(pitch, h - 1L), w);
            var src = source(address);
            if (needed > src.byteSize())
                throw new IndexOutOfBoundsException("Read would exceed the guest framebuffer");
            if (w == WIDTH && pitch == WIDTH)
                DataHeap.View.copy(src, 0, indexSegment, 0, needed);
            else
                for (int y = 0; y < h; y++)
                    DataHeap.View.copy(src, y * pitch, indexSegment, (long) y * WIDTH, w);
        }
        for (int i = 0; i < rgb.length; i++)
            rgb[i] = palette[indices[i] & 255];
        frames++;
    }

    public static long screenUpdateInProgress() {
        current();
        return 0;
    }

    /** HolyC __GrPaletteColorSet: packed BGR48 -> RGB888, ignoring pixel high nibble. */
    public static void paletteColorSet(long index, long bgr48) {
        current().color(index, bgr48);
    }

    private synchronized void color(long index, long bgr48) {
        if (!open || index < 0 || index > 15)
            return;
        int r = (int) ((bgr48 >>> 32) & 65535) / 257, g = (int) ((bgr48 >>> 16) & 65535) / 257,
            b = (int) (bgr48 & 65535) / 257;
        int color = r << 16 | g << 8 | b;
        for (int i = (int) index; i < 256; i += 16)
            palette[i] = color;
    }

    public synchronized long frameNumber() {
        return frames;
    }

    /** Copy one coherent frame into private presenter storage, only if it changed.
     * The pixels and returned frame number are captured under the same lock. */
    synchronized long copyFrameIfNew(long previous, int[] pixels) {
        if (previous != frames) {
            checkOpen();
            System.arraycopy(rgb, 0, pixels, 0, rgb.length);
        }
        return frames;
    }

    /** New snapshot owned by the caller; GUI/PNG consumers never alias guest memory. */
    public synchronized BufferedImage image() {
        checkOpen();
        var out = new BufferedImage(WIDTH, HEIGHT, BufferedImage.TYPE_INT_RGB);
        System.arraycopy(rgb, 0, ((DataBufferInt) out.getRaster().getDataBuffer()).getData(), 0, rgb.length);
        return out;
    }

    /** HolyC SetKBCallback/SetMSCallback receive managed AIR handles, not native pointers. */
    public static void setKeyboardCallback(long managed) {
        current().callback(true, managed);
    }

    public static void setMouseCallback(long managed) {
        current().callback(false, managed);
    }

    public static void setCaptureMouse(long mode) {
        var display = current();
        synchronized (display) {
            display.captured = mode != 0;
        }
    }

    private synchronized void callback(boolean key, long token) {
        if (key)
            keyboard = token;
        else
            pointer = token;
    }

    public synchronized boolean mouseCaptured() {
        return captured;
    }

    /** Post a raw HolyC key event, e.g. from a headless terminal client. */
    public synchronized boolean postKey(long character, long scan) {
        return queue(true, new long[] {character, scan});
    }

    /** Encode a physical PC scan code using the HolyC keyboard flags. */
    public static long scanCode(
            int scan, boolean down, boolean shift, boolean ctrl, boolean alt, boolean caps, boolean num) {
        if (scan < 0 || scan > 255)
            throw new IllegalArgumentException("Not a PC scan code");
        return scan | (down ? 0 : KEY_UP) | (shift ? SHIFT : NO_SHIFT) | (ctrl ? CTRL : 0) | (alt ? ALT : 0)
                | (caps ? CAPS : 0) | (num ? NUM : 0);
    }

    /** Post an already normalized mouse event. */
    public synchronized boolean postMouse(long x, long y, long z, long buttons) {
        return queue(false, new long[] {x, y, z, buttons});
    }

    /** Post an SDL-style mouse event, preserving motion, button and wheel state. */
    public synchronized boolean postMouse(MouseEvent event, Viewport viewport) {
        checkOpen();
        if (pending.size() == inputCapacity)
            return false;
        return queue(false, mouse.translate(event, viewport, captured));
    }

    private boolean queue(boolean key, long[] words) {
        checkOpen();
        if (pending.size() == inputCapacity)
            return false;
        pending.addLast(new Input(key, words));
        return true;
    }

    /**
     * Deliver up to budget events in FIFO order in the live guest scope.
     * Events can be posted before registration; they wait for their callback.
     * A stale/wrong-signature handle fails via the managed registry.
     */
    public int drainInput(int budget) {
        if (current() != this || budget < 1)
            throw new IllegalArgumentException("Need active display scope and budget");
        synchronized (this) {
            checkOpen();
            if (draining)
                throw new IllegalStateException("Only one guest input drain can run");
            draining = true;
        }
        try {
            int count = 0;
            while (count < budget) {
                Input event;
                long token;
                synchronized (this) {
                    event = pending.peekFirst();
                    if (event == null)
                        break;
                    token = event.key ? keyboard : pointer;
                    if (token == 0)
                        break;
                    pending.removeFirst();
                }
                NativeCalls.invokeManaged(token, event.words, event.key ? "JJ:J" : "JJJJ:J");
                count++;
            }
            return count;
        } finally {
            synchronized (this) {
                draining = false;
            }
        }
    }

    /** Inclusive logical bounds are 0..639/479; retain SDL letterboxing. */
    public record Viewport(int x, int y, int width, int height) {
        public Viewport {
            if (width < 1 || height < 1)
                throw new IllegalArgumentException("Empty viewport");
        }

        public static Viewport fit(int width, int height) {
            if (width < 1 || height < 1)
                throw new IllegalArgumentException("Empty drawable");
            float aspect = (float) WIDTH / HEIGHT;
            int w = width, h = height;
            if (width > height * aspect)
                w = (int) (height * aspect);
            else
                h = Math.max(1, (int) (width / aspect));
            return new Viewport((width - w) / 2, (height - h) / 2, w, h);
        }
    }

    public enum MouseAction { MOVE, DOWN, UP, WHEEL }

    public record MouseEvent(MouseAction action, int x, int y, boolean left, int wheel, int dx, int dy) {}

    /** Exact portable state translation from c/windows.c:MSCallback. */
    public static final class MouseTransport {
        private long x, y, z, buttons;

        private static long scale(long pos, long origin, long extent, long logical) {
            if (pos < origin)
                return 0;
            if (pos >= origin + extent)
                return logical - 1;
            return (long) ((pos - origin) * (double) logical / extent);
        }

        public long[] translate(MouseEvent event, Viewport viewport, boolean relative) {
            switch (event.action) {
                case MOVE -> {
                    x = event.x;
                    y = event.y;
                }
                case DOWN -> {
                    x = event.x;
                    y = event.y;
                    buttons |= event.left ? 2 : 1;
                }
                case UP -> {
                    x = event.x;
                    y = event.y;
                    buttons &= ~(event.left ? 2 : 1);
                }
                case WHEEL -> z -= event.wheel;
            }
            if (relative) {
                boolean motion = event.action == MouseAction.MOVE;
                return new long[] {WIDTH / 2 + (motion ? event.dx : 0), HEIGHT / 2 + (motion ? event.dy : 0),
                        z, buttons};
            }
            return new long[] {scale(x, viewport.x, viewport.width, WIDTH),
                    scale(y, viewport.y, viewport.height, HEIGHT), z, buttons};
        }
    }

    @Override
    public synchronized void close() {
        if (scopes != 0)
            throw new IllegalStateException("Leave guest display scopes before closing");
        closed = true;
        pending.clear();
        staticSources.clear();
        keyboard = pointer = 0;
    }
}
