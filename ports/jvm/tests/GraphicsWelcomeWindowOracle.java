import java.awt.Window;
import java.awt.image.BufferedImage;
import java.awt.event.WindowEvent;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import javax.swing.JFrame;
import javax.swing.SwingUtilities;

public final class GraphicsWelcomeWindowOracle {
    public static void main(String[] args) throws Exception {
        var fail = new AtomicReference<Throwable>();
        var app = Thread.ofPlatform().daemon().start(() -> {
            try {
                HcrtImageMain.main(new String[] {"--guest-desktop-start"});
            } catch (Throwable error) {
                fail.set(error);
                error.printStackTrace();
            }
        });
        var window = new AtomicReference<JFrame>();
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(15);
        while (window.get() == null && fail.get() == null && System.nanoTime() - deadline < 0) {
            SwingUtilities.invokeAndWait(() -> {
                for (Window w : Window.getWindows())
                    if (w instanceof JFrame f && f.isShowing() && f.getTitle().equals("Aiwnios Start.DD"))
                        window.set(f);
            });
            Thread.sleep(25);
        }
        var active = window.get();
        if (active == null)
            throw new AssertionError("Welcome was not opened", fail.get());
        try {
            long limit = System.nanoTime() + TimeUnit.SECONDS.toNanos(15);
            for (;;) {
                if (fail.get() != null)
                    throw new AssertionError("Welcome rendering failed", fail.get());
                var shot = new AtomicReference<BufferedImage>();
                SwingUtilities.invokeAndWait(() -> {
                    var panel = active.getContentPane();
                    var image = new BufferedImage(
                            panel.getWidth(), panel.getHeight(), BufferedImage.TYPE_INT_RGB);
                    var g = image.createGraphics();
                    try {
                        panel.paint(g);
                    } finally {
                        g.dispose();
                    }
                    shot.set(image);
                });
                var image = shot.get();
                int tally = 0;
                for (int y = 8; y < 28; y++)
                    for (int x = 180; x < 460; x++)
                        if (image.getRGB(x, y) != image.getRGB(0, y))
                            tally++;
                if (tally > 40) {
                    if (args.length == 1)
                        javax.imageio.ImageIO.write(image, "png", new java.io.File(args[0]));
                    System.out.println("guest-welcome-window centered glyph pixels " + tally);
                    break;
                }
                if (System.nanoTime() - limit >= 0)
                    throw new AssertionError("Original Start.DD glyphs never appeared");
                Thread.sleep(40);
            }
        } finally {
            SwingUtilities.invokeAndWait(
                    () -> active.dispatchEvent(new WindowEvent(active, WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if (app.isAlive() || fail.get() != null)
            throw new AssertionError("Welcome rendering failed", fail.get());
    }
}
