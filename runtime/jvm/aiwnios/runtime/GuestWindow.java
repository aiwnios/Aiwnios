package aiwnios.runtime;

import javax.swing.JFrame;
import javax.swing.JButton;
import javax.swing.JScrollPane;
import javax.swing.JTextArea;
import javax.swing.JPanel;
import javax.swing.SwingUtilities;
import javax.swing.Timer;
import java.awt.BorderLayout;
import java.awt.Dimension;
import java.awt.Font;
import java.awt.EventQueue;
import java.awt.Graphics;
import java.awt.Graphics2D;
import java.awt.GraphicsEnvironment;
import java.awt.RenderingHints;
import java.awt.event.InputEvent;
import java.awt.event.KeyAdapter;
import java.awt.event.KeyEvent;
import java.awt.event.MouseAdapter;
import java.awt.event.MouseEvent;
import java.awt.event.MouseWheelEvent;
import java.awt.event.WindowAdapter;
import java.awt.event.WindowEvent;
import java.awt.image.BufferedImage;
import java.awt.image.DataBufferInt;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/** Optional Java desktop frontend. No native Aiwnios or SDL runtime is loaded. */
public final class GuestWindow implements AutoCloseable {
    private final GuestDisplay display;
    private final AtomicBoolean closeRequested = new AtomicBoolean();
    private final AtomicInteger dropped = new AtomicInteger();
    private final JFrame window;
    private final Screen panel;
    private final Timer redraw;
    private volatile long presented = -1;
    private JButton openTerminal;
    private JTextArea terminal;
    private JScrollPane terminalView;
    private int editableSince;

    private record Dialog(String[] lines, String first, String second) {}

    private volatile Dialog dialog;

    // Present the modal inside the guest viewport. Input still goes through
    // the guest scan-code queue, including mouse activation of a button.
    AutoCloseable dialog(String body, String primary, String secondary) {
        var lines = new java.util.ArrayList<String>();
        for (String line : body.split("\n")) {
            while (line.length() > 62) {
                int end = line.lastIndexOf(' ', 62);
                if (end <= 0)
                    end = 62;
                lines.add(line.substring(0, end));
                line = line.substring(end).stripLeading();
            }
            lines.add(line);
        }
        var value = new Dialog(lines.stream().limit(27).toArray(String[] ::new), primary, secondary);
        if (dialog != null)
            throw new IllegalStateException("Nested guest modal");
        dialog = value;
        panel.repaint();
        return () -> {
            if (dialog == value)
                dialog = null;
            panel.repaint();
        };
    }

    private static int modalTop(Dialog value) {
        return (GuestDisplay.HEIGHT - (value.lines.length * 14 + 60)) / 2;
    }

    private static void paintDialog(Graphics2D g, GuestDisplay.Viewport view, Dialog value) {
        g.translate(view.x(), view.y());
        g.scale((double) view.width() / GuestDisplay.WIDTH, (double) view.height() / GuestDisplay.HEIGHT);
        int y = modalTop(value), h = value.lines.length * 14 + 60;
        g.setColor(java.awt.Color.BLACK);
        g.fillRect(61, y + 5, 530, h);
        g.setColor(java.awt.Color.WHITE);
        g.fillRect(55, y, 530, h);
        g.setColor(new java.awt.Color(0x0000aa));
        g.drawRect(57, y + 2, 525, h - 5);
        g.setFont(new Font(Font.MONOSPACED, Font.BOLD, 13));
        for (int i = 0; i < value.lines.length; i++)
            g.drawString(value.lines[i], 69, y + 20 + i * 14);
        var buttons = value.second.isEmpty() ? new String[] {value.first}
                                             : new String[] {value.first, value.second};
        for (int i = 0; i < buttons.length; i++) {
            int center = 320 + (2 * i - buttons.length + 1) * 72;
            g.setColor(new java.awt.Color(0x0000aa));
            g.fillRect(center - 62, y + h - 33, 124, 22);
            g.setColor(java.awt.Color.WHITE);
            String label = (i + 1) + " " + buttons[i];
            g.drawString(label, center - g.getFontMetrics().stringWidth(label) / 2, y + h - 17);
        }
    }

    private final class Screen extends JPanel {
        long frame = -1;
        // The Swing timer and paintComponent both run on the EDT. Neither
        // this image nor its backing array is shared with the guest.
        private final BufferedImage image =
                new BufferedImage(GuestDisplay.WIDTH, GuestDisplay.HEIGHT, BufferedImage.TYPE_INT_RGB);
        private final int[] pixels = ((DataBufferInt) image.getRaster().getDataBuffer()).getData();

        Screen() {
            super(true);
            setPreferredSize(new Dimension(GuestDisplay.WIDTH, GuestDisplay.HEIGHT));
        }

        @Override
        public void paintComponent(Graphics context) {
            super.paintComponent(context);
            if (frame < 0 || getWidth() < 1 || getHeight() < 1)
                return;
            var view = GuestDisplay.Viewport.fit(getWidth(), getHeight());
            var g = (Graphics2D) context.create();
            try {
                g.setRenderingHint(
                        RenderingHints.KEY_INTERPOLATION, RenderingHints.VALUE_INTERPOLATION_BILINEAR);
                g.drawImage(image, view.x(), view.y(), view.width(), view.height(), null);
                Dialog value = dialog;
                if (value != null)
                    paintDialog(g, view, value);
                presented = frame;
            } finally {
                g.dispose();
            }
        }
    }

    private GuestWindow(GuestDisplay display, String title) {
        this.display = display;
        panel = new Screen();
        panel.setBackground(java.awt.Color.BLACK);
        panel.setFocusable(true);
        panel.setFocusTraversalKeysEnabled(false);
        addInput();
        window = new JFrame(title);
        window.setDefaultCloseOperation(JFrame.DO_NOTHING_ON_CLOSE);
        window.addWindowListener(new WindowAdapter() {
            @Override
            public void windowClosing(WindowEvent e) {
                closeRequested.set(true);
            }
        });
        window.setContentPane(panel);
        window.pack();
        window.setMinimumSize(window.getSize());
        window.setVisible(true);
        panel.requestFocusInWindow();
        redraw = new Timer(16, e -> {
            if (closeRequested.get())
                return;
            long current = display.copyFrameIfNew(panel.frame, panel.pixels);
            if (current != panel.frame) {
                panel.frame = current;
                panel.repaint();
            }
        });
        redraw.start();
    }

    /** Create on the EDT; input only observes keys focused inside this window. */
    public static GuestWindow open(GuestDisplay display, String title) throws Exception {
        if (GraphicsEnvironment.isHeadless())
            throw new IllegalStateException("Use GuestDisplay alone in a headless JVM");
        if (SwingUtilities.isEventDispatchThread())
            return new GuestWindow(display, title);
        var result = new GuestWindow[1];
        EventQueue.invokeAndWait(() -> result[0] = new GuestWindow(display, title));
        return result[0];
    }

    /** Signal for the owner event loop to exit; close() performs the actual dispose. */
    public boolean closeRequested() {
        return closeRequested.get();
    }

    public int droppedInput() {
        return dropped.get();
    }

    public long presentedFrame() {
        return presented;
    }

    /** Add a scoped terminal surface without changing the existing framebuffer input target. */
    public void addTerminal(Runnable open) throws Exception {
        EventQueue.invokeAndWait(() -> {
            if (terminal != null)
                throw new IllegalStateException("Terminal already attached");
            var layout = new JPanel(new BorderLayout());
            openTerminal = new JButton("Terminal  ·  Ctrl+Alt+T");
            openTerminal.setFocusable(false);
            openTerminal.addActionListener(event -> open.run());
            terminal = new JTextArea(7, 60);
            terminal.setEditable(false);
            terminal.setFocusable(false);
            terminal.setFont(new Font(Font.MONOSPACED, Font.PLAIN, 14));
            terminalView = new JScrollPane(terminal);
            terminalView.setFocusable(false);
            terminalView.setVisible(false);
            window.setContentPane(layout);
            layout.add(openTerminal, BorderLayout.NORTH);
            layout.add(panel, BorderLayout.CENTER);
            layout.add(terminalView, BorderLayout.SOUTH);
            window.pack();
            panel.requestFocusInWindow();
        });
    }

    /** Keep the originating guest screen panel focused for actual keyboard scancodes. */
    public void revealTerminal() {
        EventQueue.invokeLater(() -> {
            if (terminalView == null || closeRequested.get())
                return;
            terminalView.setVisible(true);
            openTerminal.setEnabled(false);
            window.pack();
            panel.requestFocusInWindow();
        });
    }

    public void terminalOutput(String text) {
        EventQueue.invokeLater(() -> {
            if (terminal == null || closeRequested.get())
                return;
            terminal.append(text);
            editableSince = terminal.getDocument().getLength();
            terminal.setCaretPosition(editableSince);
        });
    }

    public void terminalEcho(int character) {
        EventQueue.invokeLater(() -> {
            if (terminal == null || closeRequested.get())
                return;
            int n = terminal.getDocument().getLength();
            if (character == '\b' && n > editableSince)
                terminal.replaceRange("", n - 1, n);
            else if (character == '\n' || character == '\r')
                terminal.append("\n");
            else if (character >= 32 && character < 127)
                terminal.append(Character.toString(character));
            terminal.setCaretPosition(terminal.getDocument().getLength());
        });
    }

    private void addInput() {
        panel.addKeyListener(new KeyAdapter() {
            @Override
            public void keyPressed(KeyEvent event) {
                send(event, true);
            }
            @Override
            public void keyReleased(KeyEvent event) {
                send(event, false);
            }
            private void send(KeyEvent event, boolean down) {
                int scan = scan(event.getKeyCode());
                if (scan != 0 && !closeRequested.get()) {
                    int mods = event.getModifiersEx();
                    long value = GuestDisplay.scanCode(scan, down, (mods & InputEvent.SHIFT_DOWN_MASK) != 0,
                            (mods & InputEvent.CTRL_DOWN_MASK) != 0,
                            (mods & (InputEvent.ALT_DOWN_MASK | InputEvent.ALT_GRAPH_DOWN_MASK)) != 0,
                            locking(KeyEvent.VK_CAPS_LOCK), locking(KeyEvent.VK_NUM_LOCK));
                    if (!display.postKey(0, value))
                        dropped.incrementAndGet();
                    event.consume();
                }
            }
        });
        var adapter = new MouseAdapter() {
            int x, y;
            boolean first = true;
            void send(MouseEvent e, GuestDisplay.MouseAction action, int wheel) {
                if (closeRequested.get() || panel.getWidth() < 1 || panel.getHeight() < 1)
                    return;
                int dx = first ? 0 : e.getX() - x, dy = first ? 0 : e.getY() - y;
                first = false;
                x = e.getX();
                y = e.getY();
                var view = GuestDisplay.Viewport.fit(panel.getWidth(), panel.getHeight());
                Dialog value = dialog;
                if (value != null && action == GuestDisplay.MouseAction.DOWN
                        && e.getButton() == MouseEvent.BUTTON1) {
                    int px = (x - view.x()) * GuestDisplay.WIDTH / view.width();
                    int py = (y - view.y()) * GuestDisplay.HEIGHT / view.height();
                    int top = modalTop(value) + value.lines.length * 14 + 27;
                    int count = value.second.isEmpty() ? 1 : 2;
                    if (py >= top && py < top + 22)
                        for (int i = 0; i < count; i++) {
                            if (Math.abs(px - (320 + (2 * i - count + 1) * 72)) < 62) {
                                for (boolean down : new boolean[] {true, false})
                                    if (!display.postKey(0,
                                                GuestDisplay.scanCode(
                                                        i + 2, down, false, false, false, false, false)))
                                        dropped.incrementAndGet();
                                return;
                            }
                        }
                }
                var event = new GuestDisplay.MouseEvent(
                        action, x, y, e.getButton() == MouseEvent.BUTTON1, wheel, dx, dy);
                if (!display.postMouse(event, view))
                    dropped.incrementAndGet();
            }
            @Override
            public void mouseEntered(MouseEvent e) {
                first = true;
            }
            @Override
            public void mouseMoved(MouseEvent e) {
                send(e, GuestDisplay.MouseAction.MOVE, 0);
            }
            @Override
            public void mouseDragged(MouseEvent e) {
                send(e, GuestDisplay.MouseAction.MOVE, 0);
            }
            @Override
            public void mousePressed(MouseEvent e) {
                send(e, GuestDisplay.MouseAction.DOWN, 0);
            }
            @Override
            public void mouseReleased(MouseEvent e) {
                send(e, GuestDisplay.MouseAction.UP, 0);
            }
            @Override
            public void mouseWheelMoved(MouseWheelEvent e) {
                send(e, GuestDisplay.MouseAction.WHEEL, -e.getWheelRotation());
            }
        };
        panel.addMouseListener(adapter);
        panel.addMouseMotionListener(adapter);
        panel.addMouseWheelListener(adapter);
    }

    private static boolean locking(int key) {
        try {
            return java.awt.Toolkit.getDefaultToolkit().getLockingKeyState(key);
        } catch (UnsupportedOperationException ignored) {
            return false;
        }
    }

    private static final String PC_KEYS = "\0\0"
            + "1234567890-=\0\0qwertyuiop[]\0\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";

    private static int scan(int key) {
        if (key >= KeyEvent.VK_A && key <= KeyEvent.VK_Z)
            return PC_KEYS.indexOf('a' + key - KeyEvent.VK_A);
        if (key >= KeyEvent.VK_0 && key <= KeyEvent.VK_9)
            return PC_KEYS.indexOf('0' + key - KeyEvent.VK_0);
        if (key >= KeyEvent.VK_NUMPAD0 && key <= KeyEvent.VK_NUMPAD9)
            return PC_KEYS.indexOf('0' + key - KeyEvent.VK_NUMPAD0);
        // Match the existing SDL adapter's contiguous F-key numbering.
        if (key >= KeyEvent.VK_F1 && key <= KeyEvent.VK_F12)
            return 0x3b + key - KeyEvent.VK_F1;
        return switch (key) {
            case KeyEvent.VK_ESCAPE -> 0x01;
            case KeyEvent.VK_MINUS, KeyEvent.VK_SUBTRACT -> 0x0c;
            case KeyEvent.VK_EQUALS -> 0x0d;
            case KeyEvent.VK_BACK_SPACE -> 0x0e;
            case KeyEvent.VK_TAB -> 0x0f;
            case KeyEvent.VK_OPEN_BRACKET -> 0x1a;
            case KeyEvent.VK_CLOSE_BRACKET -> 0x1b;
            case KeyEvent.VK_ENTER -> 0x1c;
            case KeyEvent.VK_CONTROL -> 0x1d;
            case KeyEvent.VK_SEMICOLON -> 0x27;
            case KeyEvent.VK_QUOTE -> 0x28;
            case KeyEvent.VK_BACK_QUOTE -> 0x29;
            case KeyEvent.VK_SHIFT -> 0x2a;
            case KeyEvent.VK_BACK_SLASH -> 0x2b;
            case KeyEvent.VK_COMMA -> 0x33;
            case KeyEvent.VK_PERIOD, KeyEvent.VK_DECIMAL -> 0x34;
            case KeyEvent.VK_SLASH, KeyEvent.VK_DIVIDE -> 0x35;
            case KeyEvent.VK_MULTIPLY -> 0x37;
            case KeyEvent.VK_ALT, KeyEvent.VK_ALT_GRAPH -> 0x38;
            case KeyEvent.VK_SPACE -> 0x39;
            case KeyEvent.VK_CAPS_LOCK -> 0x3a;
            case KeyEvent.VK_NUM_LOCK -> 0x45;
            case KeyEvent.VK_SCROLL_LOCK -> 0x46;
            case KeyEvent.VK_HOME -> 0x47;
            case KeyEvent.VK_UP -> 0x48;
            case KeyEvent.VK_PAGE_UP -> 0x49;
            case KeyEvent.VK_LEFT -> 0x4b;
            case KeyEvent.VK_RIGHT -> 0x4d;
            case KeyEvent.VK_ADD -> 0x4e;
            case KeyEvent.VK_END -> 0x4f;
            case KeyEvent.VK_DOWN -> 0x50;
            case KeyEvent.VK_PAGE_DOWN -> 0x51;
            case KeyEvent.VK_INSERT -> 0x52;
            case KeyEvent.VK_DELETE -> 0x53;
            case KeyEvent.VK_PAUSE -> 0x61;
            case KeyEvent.VK_PRINTSCREEN -> 0xaa;
            case KeyEvent.VK_META, KeyEvent.VK_WINDOWS -> 0xdb;
            default -> 0;
        };
    }

    @Override
    public void close() {
        closeRequested.set(true);
        if (SwingUtilities.isEventDispatchThread())
            dispose();
        else {
            try {
                EventQueue.invokeAndWait(this::dispose);
            } catch (InterruptedException interrupted) {
                EventQueue.invokeLater(this::dispose);
                Thread.currentThread().interrupt();
            } catch (java.lang.reflect.InvocationTargetException failure) {
                throw new IllegalStateException("Desktop dispose failed", failure.getCause());
            }
        }
    }

    private void dispose() {
        redraw.stop();
        window.dispose();
    }
}
