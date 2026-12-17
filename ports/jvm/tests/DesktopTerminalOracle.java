import java.awt.Component;
import java.awt.Container;
import java.awt.Point;
import java.awt.Robot;
import java.awt.Window;
import java.awt.event.InputEvent;
import java.awt.event.KeyEvent;
import java.awt.event.WindowEvent;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Supplier;
import javax.swing.JFrame;
import javax.swing.JTextArea;
import javax.swing.SwingUtilities;

/** Drive the Java desktop with real AWT key events in an isolated Xvfb session. */
public final class DesktopTerminalOracle {
    private static <T> T onEdt(Supplier<T> read) throws Exception {
        var value = new AtomicReference<T>();
        SwingUtilities.invokeAndWait(() -> value.set(read.get()));
        return value.get();
    }

    private static <T> T require(Supplier<T> read) throws Exception {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(12);
        do {
            T value = onEdt(read);
            if (value != null)
                return value;
            Thread.sleep(25);
        } while (System.nanoTime() - deadline < 0);
        throw new AssertionError("Desktop did not show the expected state");
    }

    private static JTextArea area(Container parent) {
        for (Component component : parent.getComponents()) {
            if (component instanceof JTextArea candidate && candidate.isShowing())
                return candidate;
            if (component instanceof Container nested) {
                JTextArea result = area(nested);
                if (result != null)
                    return result;
            }
        }
        return null;
    }

    private static void key(Robot robot, int key) {
        robot.keyPress(key);
        robot.keyRelease(key);
    }

    public static void main(String[] args) throws Exception {
        var error = new AtomicReference<Throwable>();
        var app = Thread.ofPlatform().daemon().start(() -> {
            try {
                HcrtImageMain.main(new String[] {"--desktop"});
            } catch (Throwable failure) {
                error.set(failure);
            }
        });
        JFrame frame = require(() -> {
            for (Window w : Window.getWindows())
                if (w instanceof JFrame candidate && w.isShowing()
                        && candidate.getTitle().startsWith("Aiwnios:"))
                    return candidate;
            return null;
        });
        try {
            Point at = onEdt(frame::getLocationOnScreen);
            Robot robot = new Robot();
            robot.setAutoDelay(45);
            robot.mouseMove(at.x + 200, at.y + 165);
            robot.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            robot.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            robot.keyPress(KeyEvent.VK_CONTROL);
            robot.keyPress(KeyEvent.VK_ALT);
            key(robot, KeyEvent.VK_T);
            robot.keyRelease(KeyEvent.VK_ALT);
            robot.keyRelease(KeyEvent.VK_CONTROL);
            JTextArea terminal = require(() -> {
                JTextArea output = area(frame);
                return output != null && output.getText().contains(">") ? output : null;
            });
            key(robot, KeyEvent.VK_6);
            key(robot, KeyEvent.VK_2);
            robot.keyPress(KeyEvent.VK_SHIFT);
            key(robot, KeyEvent.VK_8);
            robot.keyRelease(KeyEvent.VK_SHIFT);
            for (int k : new int[] {KeyEvent.VK_3, KeyEvent.VK_MINUS, KeyEvent.VK_5, KeyEvent.VK_0,
                         KeyEvent.VK_SEMICOLON, KeyEvent.VK_ENTER})
                key(robot, k);
            require(() -> terminal.getText().contains("=136\n") ? terminal.getText() : null);
            key(robot, KeyEvent.VK_1);
            robot.keyPress(KeyEvent.VK_SHIFT);
            key(robot, KeyEvent.VK_EQUALS);
            robot.keyRelease(KeyEvent.VK_SHIFT);
            key(robot, KeyEvent.VK_SEMICOLON);
            key(robot, KeyEvent.VK_ENTER);
            require(()
                            -> terminal.getText().contains("Compiler: HolyC parser rejected source")
                            ? terminal.getText()
                            : null);
            key(robot, KeyEvent.VK_5);
            robot.keyPress(KeyEvent.VK_SHIFT);
            key(robot, KeyEvent.VK_8);
            robot.keyRelease(KeyEvent.VK_SHIFT);
            for (int k : new int[] {KeyEvent.VK_1, KeyEvent.VK_7, KeyEvent.VK_SEMICOLON, KeyEvent.VK_ENTER})
                key(robot, k);
            require(() -> terminal.getText().contains("=85\n") ? terminal.getText() : null);
            robot.keyPress(KeyEvent.VK_CONTROL);
            key(robot, KeyEvent.VK_D);
            robot.keyRelease(KeyEvent.VK_CONTROL);
            String transcript = require(()
                                                -> terminal.getText().contains("terminal task has exited")
                            ? terminal.getText()
                            : null);
            if (!transcript.contains("62*3-50;\n") || !transcript.contains("5*17;\n"))
                throw new AssertionError(transcript);
            System.out.println(
                    "desktop-terminal 136, parser error, 85, EOF: physical keyboard and focused HolyC task");
        } finally {
            SwingUtilities.invokeAndWait(
                    () -> frame.dispatchEvent(new WindowEvent(frame, WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if (app.isAlive() || error.get() != null)
            throw new AssertionError("Desktop did not shut down cleanly", error.get());
    }
}
