import java.awt.Rectangle;
import java.awt.Robot;
import java.awt.Window;
import java.awt.event.InputEvent;
import java.awt.event.KeyEvent;
import java.awt.event.WindowEvent;
import java.awt.image.BufferedImage;
import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.Base64;
import java.util.HashSet;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Predicate;
import javax.imageio.ImageIO;
import javax.swing.JFrame;
import javax.swing.SwingUtilities;

/** Physical input, output as exact guest font glyphs, and native-free boot. */
public final class GraphicsShellWindowOracle {
    // Exact glyphs for this test from Src/FontStd.HC. The guest bitmap layer
    // expands each row LSB-first; colors may differ between prompt and output.
    private static final long PROMPT = 0x000c18306030180cL, EQ = 0x0000007e007e0000L;
    private static final long EIGHT = 0x003c66663c66663cL, FIVE = 0x003c6660603e067eL;
    private static final long NINE = 0x001c30607c66663cL, DASH = 0x000000007e000000L;
    private static final long ONE = 0x007e181818181c18L, ZERO = 0x003c666e7e76663cL;

    private static final long SEVEN = 0x000c0c0c1830607eL, TWO = 0x007e0c183060663cL;
    private static final long CAPITAL_C = 0x003c66060606663cL;

    private static void press(Robot keyboard, int... keys) {
        for (int key : keys) {
            keyboard.keyPress(key);
            keyboard.keyRelease(key);
        }
    }

    private static long glyph(BufferedImage image, int col, int row) {
        long shape = 0;
        int background = image.getRGB(col * 8, row * 8);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                if (image.getRGB(col * 8 + x, row * 8 + y) != background)
                    shape |= 1L << (y * 8 + x);
        return shape;
    }

    private static boolean contains(BufferedImage image, long... expected) {
        return containsFrom(image, 1, expected);
    }

    private static boolean containsFrom(BufferedImage image, int left, long... expected) {
        if (image.getWidth() != 640 || image.getHeight() != 480)
            return false;
        for (int y = 2; y <= 58; y++)
            for (int x = left; x + expected.length <= 79; x++) {
                boolean matches = true;
                for (int i = 0; i < expected.length; i++)
                    if (glyph(image, x + i, y) != expected[i]) {
                        matches = false;
                        break;
                    }
                if (matches)
                    return true;
            }
        return false;
    }

    private static int firstPromptRow(BufferedImage image) {
        for (int row = 0; row < image.getHeight() / 8; row++)
            if (glyph(image, 4, row) == PROMPT || glyph(image, 28, row) == PROMPT)
                return row;
        return -1;
    }

    private static boolean welcomeVisible(BufferedImage image) {
        if (image.getWidth() != 640 || image.getHeight() != 480)
            return false;
        int glyphPixels = 0;
        int top = firstPromptRow(image) * 8;
        for (int y = 16; y < top; y++)
            for (int x = 180; x < 400; x++)
                if ((image.getRGB(x, y) & 0xffffff) == 0x0000aa)
                    glyphPixels++;
        // The title alone still shows when the prompt obscures Start.DD.
        // Look for red link ink above it inside the shell's horizontal span.
        if (glyphPixels <= 40)
            return false;
        for (int y = 16; y < top; y++)
            for (int x = 8; x < 400; x++)
                if ((image.getRGB(x, y) & 0xffffff) == 0xaa0000)
                    return true;
        return false;
    }

    private static BufferedImage paint(JFrame frame) throws Exception {
        var result = new AtomicReference<BufferedImage>();
        SwingUtilities.invokeAndWait(() -> {
            var panel = frame.getContentPane();
            var img = new BufferedImage(panel.getWidth(), panel.getHeight(), BufferedImage.TYPE_INT_RGB);
            var g = img.createGraphics();
            try {
                panel.paint(g);
            } finally {
                g.dispose();
            }
            result.set(img);
        });
        return result.get();
    }

    private static BufferedImage await(JFrame frame, AtomicReference<Throwable> error,
            Predicate<BufferedImage> condition, String message) throws Exception {
        return await(frame, error, condition, message, 12);
    }

    private static BufferedImage await(JFrame frame, AtomicReference<Throwable> error,
            Predicate<BufferedImage> condition, String message, int seconds) throws Exception {
        long end = System.nanoTime() + TimeUnit.SECONDS.toNanos(seconds);
        do {
            if (error.get() != null)
                throw new AssertionError("Guest shell failed", error.get());
            BufferedImage image = paint(frame);
            if (condition.test(image))
                return image;
            Thread.sleep(25);
        } while (System.nanoTime() - end < 0);
        throw new AssertionError(message);
    }

    private record Red(int count, long signature) {}

    private static Red red(BufferedImage image, int top) {
        if (image.getWidth() != 640 || image.getHeight() != 480)
            return new Red(0, 0);
        long signature = 0xcbf29ce484222325L;
        int count = 0;
        for (int y = top * 8; y < 59 * 8; y++)
            for (int x = 8; x < 79 * 8; x++) {
                int color = image.getRGB(x, y);
                int r = color >>> 16 & 255, g = color >>> 8 & 255, b = color & 255;
                if (r > 100 && r > g * 2 && r > b * 2) {
                    count++;
                    signature = (signature ^ (y * 640L + x)) * 0x100000001b3L;
                }
            }
        return new Red(count, signature);
    }

    private static void type(Robot keyboard, String input) {
        for (char ch : input.toCharArray()) {
            boolean shift = Character.isUpperCase(ch) || ch == '#' || ch == '"' || ch == ':' || ch == '!'
                    || ch == '*' || ch == '+' || ch == '(' || ch == ')' || ch == '_' || ch == '%' || ch == '{'
                    || ch == '}' || ch == '<' || ch == '>' || ch == '&';
            int key = switch (ch) {
                case '#' -> KeyEvent.VK_3;
                case '"' -> KeyEvent.VK_QUOTE;
                case ':' -> KeyEvent.VK_SEMICOLON;
                case '!' -> KeyEvent.VK_1;
                case '*' -> KeyEvent.VK_8;
                case '+' -> KeyEvent.VK_EQUALS;
                case '(' -> KeyEvent.VK_9;
                case ')' -> KeyEvent.VK_0;
                case '_' -> KeyEvent.VK_MINUS;
                case '%' -> KeyEvent.VK_5;
                case '{' -> KeyEvent.VK_OPEN_BRACKET;
                case '}' -> KeyEvent.VK_CLOSE_BRACKET;
                case '<' -> KeyEvent.VK_COMMA;
                case '>' -> KeyEvent.VK_PERIOD;
                case '&' -> KeyEvent.VK_7;
                default -> KeyEvent.getExtendedKeyCodeForChar(ch);
            };
            if (shift)
                keyboard.keyPress(KeyEvent.VK_SHIFT);
            press(keyboard, key);
            if (shift)
                keyboard.keyRelease(KeyEvent.VK_SHIFT);
        }
        press(keyboard, KeyEvent.VK_ENTER);
    }

    private record Scene(int sky, long signature) {}

    private static Scene talonsScene(BufferedImage image) {
        if (image.getWidth() != 640 || image.getHeight() != 480)
            return new Scene(0, 0);
        long signature = 0xcbf29ce484222325L;
        int sky = 0;
        for (int y = 64; y < 400; y++)
            for (int x = 64; x < 576; x++) {
                int color = image.getRGB(x, y);
                int r = color >>> 16 & 255, g = color >>> 8 & 255, b = color & 255;
                // Original DrawHorizon fills the sky with LTCYAN.
                if (g > 160 && b > 160 && r * 3 < Math.min(g, b) * 2)
                    sky++;
                signature = (signature ^ color) * 0x100000001b3L;
            }
        return new Scene(sky, signature);
    }

    private static void checkJiffies(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard)
            throws Exception {
        // Talons polls a 25 ms deadline inside a draw, before Refresh.
        // Bound the loop by the independent host-backed clock on regression.
        type(keyboard,
                "I64 JiffyCheck(){I64 t=cnts.jiffies;F64 end=tS+0.25;"
                        + "while(tS<end && cnts.jiffies-t<25){}return 85*(cnts.jiffies-t>=25);}");
        type(keyboard, "JiffyCheck;");
        await(frame, failure,
                img
                -> contains(img, EQ, EIGHT, FIVE),
                "cnts.jiffies did not advance inside a non-yielding draw", 8);
    }

    private static void interruptGuest(Robot keyboard) {
        keyboard.keyPress(KeyEvent.VK_CONTROL);
        keyboard.keyPress(KeyEvent.VK_ALT);
        try {
            press(keyboard, KeyEvent.VK_C);
        } finally {
            keyboard.keyRelease(KeyEvent.VK_ALT);
            keyboard.keyRelease(KeyEvent.VK_CONTROL);
        }
    }

    private static void checkBreak(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard)
            throws Exception {
        keyboard.setAutoDelay(30);
        type(keyboard, "U0 WaitBreak(){try {while(TRUE) Refresh;} catch PutExcept;}");
        type(keyboard, "WaitBreak;");
        Thread.sleep(500);
        interruptGuest(keyboard);
        Thread.sleep(400);
        type(keyboard, "21*2+9;");
        await(frame, failure,
                img
                -> contains(img, EQ, FIVE, ONE),
                "Focused guest did not catch Break and recover its original prompt");
    }

    private static int ink(BufferedImage image, int left, int top, int width, int height) {
        int n = 0;
        for (int y = top; y < top + height; y++)
            for (int x = left; x < left + width; x++)
                if ((image.getRGB(x, y) & 0xffffff) == 0)
                    n++;
        return n;
    }

    private static void playTicTacToe(JFrame frame, AtomicReference<Throwable> failure, Robot robot,
            Rectangle area, String screenshot) throws Exception {
        robot.setAutoDelay(30);
        robot.mouseMove(area.x + 450, area.y + 185);
        type(robot, "#include \"T:/Demo/Games/TicTacToe.HC\";");
        await(frame, failure,
                img
                -> ink(img, 197, 110, 7, 290) > 1100 && ink(img, 297, 110, 7, 290) > 1100
                        && ink(img, 118, 126, 64, 64) == 0 && ink(img, 218, 126, 64, 64) == 0,
                "Stock TicTacToe did not draw the initial grid");
        // Its floating turn preview follows the mouse. Move it off the board
        // before checking each committed mark, or the cursor alone can pass.
        for (int move = 0; move < 2; move++) {
            boolean second = move == 1;
            int x = 150 + 100 * move;
            robot.mouseMove(area.x + x, area.y + 158);
            await(frame, failure,
                    img
                    -> ink(img, x - 32, 126, 64, 64) > (second ? 700 : 400),
                    "Guest did not preview the active player's mark");
            robot.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            Thread.sleep(150);
            robot.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            Thread.sleep(150);
            robot.mouseMove(area.x + 450, area.y + 185);
            var board = await(frame, failure,
                    img
                    -> ink(img, 418, 153, 64, 64) > (second ? 400 : 700) && ink(img, 118, 126, 64, 64) > 400
                            && ink(img, 147, 155, 7, 7) > 15 && ink(img, 247, 155, 7, 7) == 0
                            && (second ? ink(img, 218, 126, 64, 64) > 700 : ink(img, 218, 126, 64, 64) == 0),
                    "Stock TicTacToe lost the committed " + (second ? "O" : "X"));
            if (screenshot != null)
                ImageIO.write(board, "png", Path.of(screenshot + "-move" + move + ".png").toFile());
        }
        interruptGuest(robot);
        await(frame, failure,
                img
                -> ink(img, 197, 110, 7, 290) < 100 && containsFrom(img, 0, PROMPT),
                "Stock TicTacToe did not release its board on Ctrl+Alt+C");
        type(robot, "21*2+9;");
        await(frame, failure,
                img -> containsFrom(img, 0, EQ, FIVE, ONE), "Shell did not recover after TicTacToe");
    }

    private static long pasture(BufferedImage image) {
        int green = 0, river = 0;
        long hash = 1;
        // Exclude the clock and the window border. Moving sprites, not
        // ticking text or a blinking shell cursor, must change this region.
        for (int y = 40; y < 462; y += 2)
            for (int x = 20; x < 620; x += 2) {
                int color = image.getRGB(x, y) & 0xffffff;
                if (color == 0x55ff55)
                    green++;
                else if (color == 0x0000aa)
                    river++;
                hash = hash * 31 + color;
            }
        return green > 44000 && river > 450 ? hash : 0;
    }

    private static void playRawHide(JFrame frame, AtomicReference<Throwable> failure, Robot robot,
            String screenshot) throws Exception {
        robot.setAutoDelay(30);
        type(robot, "#include \"T:/Demo/Games/RawHide.HC\";");
        await(frame, failure,
                img
                -> (img.getRGB(262, 277) & 0xffffff) == 0x0000aa
                        && (img.getRGB(378, 289) & 0xffffff) == 0x0000aa && ink(img, 62, 303, 520, 8) > 1800,
                "Stock RawHide never opened its OK dialog", 30);
        press(robot, KeyEvent.VK_ENTER);
        var a = await(frame, failure,
                img -> pasture(img) != 0, "Stock RawHide did not draw the cattle and river", 35);
        long first = pasture(a);
        var b = await(frame, failure, img -> {
            long h = pasture(img);
            return h != 0 && h != first;
        }, "RawHide stopped after its first pasture frame", 20);
        if (screenshot != null) {
            ImageIO.write(a, "png", Path.of(screenshot + "-herd0.png").toFile());
            ImageIO.write(b, "png", Path.of(screenshot + "-herd1.png").toFile());
        }
        // RawHide waits for a KEY_UP message after its ESC KEY_DOWN.
        robot.keyPress(KeyEvent.VK_ESCAPE);
        try {
            Thread.sleep(1000);
        } finally {
            robot.keyRelease(KeyEvent.VK_ESCAPE);
        }
        await(frame, failure,
                img
                -> pasture(img) == 0 && containsFrom(img, 0, PROMPT),
                "RawHide did not restore its shell after Escape", 25);
        type(robot, "21*2+9;");
        await(frame, failure,
                img -> containsFrom(img, 0, EQ, FIVE, ONE), "Shell did not recover after RawHide");
    }

    private static void playTalons(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard,
            BufferedImage first, PrintStream output, String screenshot) throws Exception {
        int initialSky = talonsScene(first).sky();
        type(keyboard, "#include \"T:/Demo/Games/Talons.HC\";");
        var frameA = await(frame, failure,
                img
                -> talonsScene(img).sky() > initialSky + 4000,
                "The original Talons DrawHorizon never drew a sky",
                Integer.getInteger("hcrt.talonsStartTimeout", 90));
        Scene a = talonsScene(frameA);
        var frameB = await(frame, failure,
                img
                -> talonsScene(img).sky() > initialSky + 4000
                        && talonsScene(img).signature() != a.signature(),
                "Original Talons never drew a second distinct flight frame");
        Scene b = talonsScene(frameB);
        if (screenshot != null) {
            ImageIO.write(frameA, "png", Path.of(screenshot + "-frame-a.png").toFile());
            ImageIO.write(frameB, "png", Path.of(screenshot + "-frame-b.png").toFile());
        }
        output.printf("stock-talons sky pixels %d -> %d, frames %016x -> %016x%n", a.sky(), b.sky(),
                a.signature(), b.signature());
        // Talons initializes roll to zero. The cursor-right handler is the
        // only code that can make it nonzero in this run.
        press(keyboard, KeyEvent.VK_RIGHT);
        Thread.sleep(400);
        press(keyboard, KeyEvent.VK_ESCAPE);
        await(frame, failure,
                img
                -> talonsScene(img).sky() <= initialSky + 200 && contains(img, PROMPT),
                "Physical Escape did not return from Talons to the original prompt", 30);
        type(keyboard, "roll!=0;");
        await(frame, failure,
                img -> contains(img, EQ, ONE), "The physical Right key did not update Talons roll");
        // Talons defines exactly 24 functions. The old prompt could still
        // evaluate an expression but rejected every subsequent definition.
        type(keyboard, "I64 AfterTalons(I64 n){return n*2+9;}");
        type(keyboard, "AfterTalons(21);");
        var finalFrame = await(frame, failure,
                img
                -> contains(img, EQ, FIVE, ONE),
                "Physical post-Talons command did not visibly return 51");
        if (screenshot != null)
            ImageIO.write(finalFrame, "png", Path.of(screenshot).toFile());
    }

    private record Road(int colors, long signature) {}

    private static Road roadScene(BufferedImage image) {
        if (image.getWidth() != 640 || image.getHeight() != 480)
            return new Road(0, 0);
        var colors = new HashSet<Integer>();
        long signature = 0xcbf29ce484222325L;
        // Exclude the menu/status border, clock text, and the right-hand
        // AutoComplete StandBy popup (x>=392, y=88..272), which may finish
        // rendering after `first` is captured; the Varoom track, cars, and
        // bushes cover the rest of the interior.
        for (int y = 48; y < 440; y += 2)
            for (int x = 24; x < 616; x += 2) {
                if (x >= 392 && y >= 88 && y < 272)
                    continue;
                int color = image.getRGB(x, y) & 0xffffff;
                colors.add(color);
                signature = (signature ^ color) * 0x100000001b3L;
            }
        return new Road(colors.size(), signature);
    }

    private static void playVaroom(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard,
            BufferedImage first, PrintStream output, String screenshot) throws Exception {
        int initialColors = roadScene(first).colors();
        type(keyboard, "21*2+9;");
        await(frame, failure, img -> contains(img, EQ, FIVE, ONE), "Varoom probe: shell did not evaluate 51");
        output.println("varoom-debug shell command works");
        type(keyboard, "#include \"T:/Demo/Games/Varoom.HC\";");
        output.println("varoom-debug include sent");
        BufferedImage frameA;
        try {
            frameA = await(frame, failure,
                    img
                    -> roadScene(img).colors() > initialColors + 6,
                    "The original Varoom DrawIt never drew its track",
                    Integer.getInteger("hcrt.varoomStartTimeout", 90));
        } catch (AssertionError failed) {
            var last = paint(frame);
            output.printf("varoom-debug initial-colors=%d last-colors=%d last-signature=%016x%n",
                    initialColors, roadScene(last).colors(), roadScene(last).signature());
            if (screenshot != null)
                ImageIO.write(last, "png", Path.of(screenshot + ".failed.png").toFile());
            throw failed;
        }
        Road a = roadScene(frameA);
        var frameB = await(frame, failure,
                img
                -> roadScene(img).colors() > initialColors + 6 && roadScene(img).signature() != a.signature(),
                "Original Varoom never drew a second distinct frame");
        Road b = roadScene(frameB);
        if (screenshot != null) {
            ImageIO.write(frameA, "png", Path.of(screenshot + "-frame-a.png").toFile());
            ImageIO.write(frameB, "png", Path.of(screenshot + "-frame-b.png").toFile());
        }
        output.printf("stock-varoom colors %d -> %d, frames %016x -> %016x%n", a.colors(), b.colors(),
                a.signature(), b.signature());
        // Accelerate, steer, then let the menu Exit restore the shell.
        press(keyboard, KeyEvent.VK_UP, KeyEvent.VK_UP);
        Thread.sleep(300);
        press(keyboard, KeyEvent.VK_RIGHT);
        Thread.sleep(300);
        press(keyboard, KeyEvent.VK_ESCAPE);
        await(frame, failure,
                img
                -> roadScene(img).colors() <= initialColors + 1 && contains(img, PROMPT),
                "Physical Escape did not return from Varoom to the original prompt", 45);
        type(keyboard, "21*2+9;");
        var finalFrame = await(frame, failure,
                img
                -> contains(img, EQ, FIVE, ONE),
                "Physical post-Varoom command did not visibly return 51");
        if (screenshot != null)
            ImageIO.write(finalFrame, "png", Path.of(screenshot).toFile());
    }

    private static void restartTalons(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard,
            BufferedImage first, PrintStream output, boolean save) throws Exception {
        int initialSky = talonsScene(first).sky();
        if (save) {
            // Start with an unrounded value. The original game's RegWrite
            // on exit must replace it with its own four-decimal representation.
            type(keyboard, "RegWrite(\"TempleOS/Talons\",\"F64 best_score=123.45674;\");");
            await(frame, failure,
                    img -> contains(img, EQ, ONE), "Could not initialize the isolated score fixture");
        }
        type(keyboard, "#include \"T:/Demo/Games/Talons.HC\";");
        await(frame, failure,
                img
                -> talonsScene(img).sky() > initialSky + 4000,
                "Talons never reached the first round", 90);
        for (int i = 0; i < 5; i++)
            press(keyboard, KeyEvent.VK_RIGHT);
        // Wait for the keyboard events to reach HolyC, not only AWT.
        Thread.sleep(1000);
        press(keyboard, KeyEvent.VK_ENTER);
        // The old framebuffer can stay up during the expensive map rebuild.
        // Confirm that the bank angle reset after Escape.
        Thread.sleep(3000);
        var before = talonsScene(paint(frame));
        await(frame, failure,
                img
                -> talonsScene(img).sky() > initialSky + 4000
                        && talonsScene(img).signature() != before.signature(),
                "Talons never redrew after Enter", 100);
        press(keyboard, KeyEvent.VK_ESCAPE);
        await(frame, failure,
                img
                -> talonsScene(img).sky() <= initialSky + 200 && contains(img, PROMPT),
                "Escape did not leave the restarted Talons round", 90);
        type(keyboard, "roll==0;");
        await(frame, failure, img -> contains(img, EQ, ONE), "Restart did not reset the bank angle");
        type(keyboard, "21*2+9;");
        await(frame, failure,
                img -> contains(img, EQ, FIVE, ONE), "The post-restart prompt did not evaluate 51");
        output.println("stock-talons physical Enter restarted the round, reset roll and returned to shell");
    }

    private static void restoreTalonsScore(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard)
            throws Exception {
        type(keyboard, "RegExe(\"TempleOS/Talons\");");
        type(keyboard, "51*(best_score==123.4567);");
        await(frame, failure,
                img -> contains(img, EQ, FIVE, ONE), "Saved Talons score did not reload in the next JVM");
    }

    private static void playCollision(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard,
            BufferedImage first, PrintStream output, String screenshot) throws Exception {
        String command = "#include \"T:/Demo/Games/Collision.HC\"";
        for (char ch : command.toCharArray()) {
            boolean shift = Character.isUpperCase(ch) || ch == '#' || ch == '"' || ch == ':';
            int key = switch (ch) {
                case '#' -> KeyEvent.VK_3;
                case '"' -> KeyEvent.VK_QUOTE;
                case ':' -> KeyEvent.VK_SEMICOLON;
                default -> KeyEvent.getExtendedKeyCodeForChar(ch);
            };
            if (shift)
                keyboard.keyPress(KeyEvent.VK_SHIFT);
            press(keyboard, key);
            if (shift)
                keyboard.keyRelease(KeyEvent.VK_SHIFT);
        }
        press(keyboard, KeyEvent.VK_SEMICOLON, KeyEvent.VK_ENTER);
        int top = firstPromptRow(first);
        Red prior = red(first, top);
        var ballA = await(frame, failure,
                img -> red(img, top).count() > prior.count() + 160, "No red balls from stock HolyC DrawIt");
        Red a = red(ballA, top);
        var ballB = await(frame, failure,
                img
                -> red(img, top).count() > prior.count() + 160 && red(img, top).signature() != a.signature(),
                "The presented stock balls never moved");
        Red b = red(ballB, top);
        output.printf("stock-collision presented red pixels %d -> %d, masks %016x -> %016x%n", a.count(),
                b.count(), a.signature(), b.signature());
        if (screenshot != null) {
            ImageIO.write(ballA, "png", Path.of(screenshot + "-frame-a.png").toFile());
            ImageIO.write(ballB, "png", Path.of(screenshot + "-frame-b.png").toFile());
        }
        press(keyboard, KeyEvent.VK_ESCAPE);
        await(frame, failure,
                img
                -> red(img, top).count() <= prior.count() + 30 && contains(img, PROMPT),
                "Physical Escape did not return to the unobstructed original prompt");
        press(keyboard, KeyEvent.VK_2, KeyEvent.VK_1);
        keyboard.keyPress(KeyEvent.VK_SHIFT);
        press(keyboard, KeyEvent.VK_8);
        keyboard.keyRelease(KeyEvent.VK_SHIFT);
        press(keyboard, KeyEvent.VK_2);
        keyboard.keyPress(KeyEvent.VK_SHIFT);
        press(keyboard, KeyEvent.VK_EQUALS);
        keyboard.keyRelease(KeyEvent.VK_SHIFT);
        press(keyboard, KeyEvent.VK_9, KeyEvent.VK_SEMICOLON, KeyEvent.VK_ENTER);
        var finalFrame = await(frame, failure,
                img
                -> contains(img, EQ, FIVE, ONE),
                "Physical post-game HolyC command did not visibly return 51");
        if (screenshot != null)
            ImageIO.write(finalFrame, "png", Path.of(screenshot).toFile());
    }

    private static void playAudio(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard)
            throws Exception {
        type(keyboard, "Beep;");
        type(keyboard, "MusicSettingsRst; Play(\"5sAC\");");
        type(keyboard, "music.mute=1; Play(\"5sG\"); music.mute=0;");
        type(keyboard, "Play(\"!\");");
        type(keyboard, "music.play_note_num+50;");
        await(frame, failure,
                img
                -> contains(img, EQ, FIVE, ONE),
                "The muted HolyC score did not advance exactly one note");
    }

    private static void playGrPrint(JFrame frame, AtomicReference<Throwable> failure, Robot keyboard)
            throws Exception {
        keyboard.setAutoDelay(30);
        type(keyboard, "Print(\"binary %b then %*.*f\",5,7,3,7.25);");
        type(keyboard, "CDC *gpd=DCNew(96,32); DCFill(gpd,0); gpd->color=15;");
        type(keyboard, "GrPrint(gpd,0,0,\"Game Over\")+42;");
        await(frame, failure,
                img -> contains(img, EQ, FIVE, ONE), "GrPrint literal did not draw nine glyphs");
        type(keyboard, "GrPrint(gpd,0,8,\"%s:%5.1f/%d\",\"Hud\",12.5,-7)+60;");
        await(frame, failure,
                img -> contains(img, EQ, SEVEN, TWO), "GrPrint lost its string, F64, or I64 argument");
        // This is the PAL8 hash of the same two strings from unmodified
        // native HCRT GrPrint on a 96x32 black device context.
        type(keyboard,
                "I64 GPDHash(){I64 i,h=0;for(i=0;i<3072;i++)h=(h*31+gpd->body[i])&4294967295;return h;}");
        type(keyboard, "GPDHash==2184357926;");
        await(frame, failure, img -> contains(img, EQ, ONE), "GrPrint framebuffer differs from native");
        type(keyboard, "GrPrint(gpd,0,16,\"%s\");");
        await(frame, failure,
                img -> contains(img, CAPITAL_C), "GrPrint did not reject a missing format argument");
        type(keyboard, "DCDel(gpd);");
    }

    public static void main(String[] args) throws Exception {
        boolean collision = args.length > 0 && args[0].equals("--collision");
        boolean talons = args.length > 0 && args[0].equals("--talons");
        boolean varoom = args.length > 0 && args[0].equals("--varoom");
        boolean clock = args.length > 0 && args[0].equals("--talons-clock");
        boolean save = args.length > 0 && args[0].equals("--talons-save");
        boolean restore = args.length > 0 && args[0].equals("--talons-restore");
        boolean restart = save || args.length > 0 && args[0].equals("--talons-restart");
        boolean audio = args.length > 0 && args[0].equals("--audio");
        boolean grPrint = args.length > 0 && args[0].equals("--grprint");
        boolean checkBreak = args.length > 0 && args[0].equals("--break");
        boolean tic = args.length > 0 && args[0].equals("--tictactoe");
        boolean herd = args.length > 0 && args[0].equals("--rawhide");
        boolean links = args.length > 0 && args[0].equals("--desktop-links");
        boolean jobs = args.length > 0 && args[0].equals("--job-queue");
        boolean ap = jobs && Integer.getInteger("aiwnios.mpCnt", 1) > 1;
        boolean combined = jobs || links || herd || tic || checkBreak || clock || grPrint || audio
                || collision || talons || varoom || restart || restore
                || args.length > 0 && args[0].equals("--combined");
        String screenshot = args.length > (combined ? 1 : 0) ? args[combined ? 1 : 0] : null;
        System.setProperty("hcrt.graphicsShellVerify", "true");
        var failure = new AtomicReference<Throwable>();
        var output = System.out;
        var captured = new ByteArrayOutputStream();
        var app = Thread.ofPlatform().daemon().start(() -> {
            try (var capture = new PrintStream(captured)) {
                System.setOut(capture);
                HcrtImageMain.main(combined ? new String[0] : new String[] {"--guest-desktop-shell"});
            } catch (Throwable t) {
                failure.set(t);
            } finally {
                System.setOut(output);
                output.print(captured);
            }
        });
        var window = new AtomicReference<JFrame>();
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(15);
        while (window.get() == null && failure.get() == null && System.nanoTime() - deadline < 0) {
            SwingUtilities.invokeAndWait(() -> {
                for (Window w : Window.getWindows())
                    if (w instanceof JFrame f && f.isShowing() && f.getTitle().equals("Aiwnios HolyC shell"))
                        window.set(f);
            });
            Thread.sleep(25);
        }
        JFrame frame = window.get();
        if (frame == null)
            throw new AssertionError("Verified shell window did not appear", failure.get());
        try {
            // The window appears before the full guest desktop and AC index
            // are ready. Keep command and game timeouts independent of boot.
            var first = await(frame, failure,
                    img
                    -> contains(img, PROMPT) && (!combined || welcomeVisible(img)),
                    "Missing CmdLinePmt glyph or obscured welcome links in the guest framebuffer", 30);
            if (contains(first, EQ, EIGHT, FIVE))
                throw new AssertionError("Fixture answer already visible");
            var bounds = new AtomicReference<Rectangle>();
            SwingUtilities.invokeAndWait(() -> {
                var panel = frame.getContentPane();
                bounds.set(new Rectangle(panel.getLocationOnScreen(), panel.getSize()));
                if (panel.getComponentCount() != 0)
                    throw new AssertionError("Unexpected host terminal widget");
            });
            var area = bounds.get();
            Robot keyboard = new Robot();
            keyboard.setAutoDelay(75);
            if (combined && args[0].equals("--combined")) {
                keyboard.mouseMove(area.x + 3, area.y + 3);
                var menu = await(frame, failure, img -> {
                    int blue = 0, yellow = 0;
                    for (int y = 0; y < 40; y++)
                        for (int x = 0; x < 55; x++) {
                            int color = img.getRGB(x, y) & 0xffffff;
                            if (color == 0x0000aa)
                                blue++;
                            if (color == 0xffff55)
                                yellow++;
                        }
                    return blue > 180 && yellow > 20;
                }, "Guest File menu did not open on hover");
                if (screenshot != null)
                    ImageIO.write(menu, "png", Path.of(screenshot + "-menu.png").toFile());
            }
            keyboard.mouseMove(area.x + 250, area.y + 45);
            keyboard.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            keyboard.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            if (jobs) {
                keyboard.setAutoDelay(24);
                type(keyboard, "#include \"T:/JobsCPU0.HC\";");
                await(frame, failure, img -> contains(img, EQ, EIGHT, FIVE), "JobQue did not return 85");
                if (ap) {
                    type(keyboard, "#include \"T:/JobsCPU1.HC\";");
                    await(frame, failure,
                            img -> contains(img, EQ, EIGHT, EIGHT), "AP Spawn and JobQue did not return 88");
                    type(keyboard, "JobResGet(ap_prior);");
                    type(keyboard, "JobResGet(ap_auto);");
                }
                type(keyboard, "JobResGet(job_prior);");
                type(keyboard, "JobQue(&JobWrong,NULL,0);");
                type(keyboard, "JobQue(&JobWork,NULL,mp_cnt);");
                type(keyboard, "JobQue(&JobWork,1,0);");
                type(keyboard, "JobRecover;");
                type(keyboard, "JobBatch;");
                await(frame, failure,
                        img -> contains(img, EQ, FIVE, ONE), "JobQue did not recover and return 51");
            } else if (links) {
                keyboard.setAutoDelay(24);
                type(keyboard, "#include \"T:/DesktopLinks.HC\";");
                await(frame, failure,
                        img -> contains(img, EQ, EIGHT, FIVE), "Desktop links did not return 85");
                type(keyboard, "IsPixCovered0(Fs,-1,0);");
                type(keyboard, "WinScrollNull(Fs,NULL);");
                type(keyboard, "CDoc *owned=DocNew;");
                type(keyboard, "DocClear(owned,FALSE);");
                type(keyboard, "owned->head.next=NULL;");
                type(keyboard, "DocDel(owned);");
                type(keyboard, "owned->head.next=owned;");
                type(keyboard, "DocDel(owned);");
                type(keyboard, "DocDel(owned);");
                type(keyboard, "21*2+9;");
                await(frame, failure,
                        img -> contains(img, EQ, FIVE, ONE), "Rejected desktop calls did not recover");
            } else if (herd)
                playRawHide(frame, failure, keyboard, screenshot);
            else if (tic)
                playTicTacToe(frame, failure, keyboard, area, screenshot);
            else if (checkBreak)
                checkBreak(frame, failure, keyboard);
            else if (collision)
                playCollision(frame, failure, keyboard, first, output, screenshot);
            else if (grPrint)
                playGrPrint(frame, failure, keyboard);
            else if (audio)
                playAudio(frame, failure, keyboard);
            else if (clock)
                checkJiffies(frame, failure, keyboard);
            else if (restore)
                restoreTalonsScore(frame, failure, keyboard);
            else if (restart)
                restartTalons(frame, failure, keyboard, first, output, save);
            else if (talons)
                playTalons(frame, failure, keyboard, first, output, screenshot);
            else if (varoom)
                playVaroom(frame, failure, keyboard, first, output, screenshot);
            else {
                press(keyboard, KeyEvent.VK_9, KeyEvent.VK_5, KeyEvent.VK_MINUS, KeyEvent.VK_1, KeyEvent.VK_0,
                        KeyEvent.VK_9, KeyEvent.VK_BACK_SPACE, KeyEvent.VK_SEMICOLON);
                await(frame, failure,
                        img
                        -> contains(img, NINE, FIVE, DASH, ONE, ZERO),
                        "Physical keyboard input not echoed in the guest DolDoc");
                press(keyboard, KeyEvent.VK_ENTER);
                await(frame, failure,
                        img
                        -> contains(img, EQ, EIGHT, FIVE) && (!combined || welcomeVisible(img)),
                        "Expected =85 glyphs were not drawn in the guest framebuffer");
                press(keyboard, KeyEvent.VK_1, KeyEvent.VK_SPACE);
                keyboard.keyPress(KeyEvent.VK_SHIFT);
                press(keyboard, KeyEvent.VK_EQUALS);
                keyboard.keyRelease(KeyEvent.VK_SHIFT);
                press(keyboard, KeyEvent.VK_SPACE, KeyEvent.VK_SEMICOLON, KeyEvent.VK_ENTER);
                await(frame, failure,
                        img -> contains(img, CAPITAL_C), "Original guest compiler did not draw its error");
                press(keyboard, KeyEvent.VK_9, KeyEvent.VK_9, KeyEvent.VK_MINUS, KeyEvent.VK_2, KeyEvent.VK_7,
                        KeyEvent.VK_SEMICOLON, KeyEvent.VK_ENTER);
                var image = await(frame, failure,
                        img
                        -> contains(img, EQ, SEVEN, TWO) && (!combined || welcomeVisible(img)),
                        "Expected =72 glyphs after recovery in the same guest task");
                if (screenshot != null)
                    ImageIO.write(image, "png", Path.of(screenshot).toFile());
            }
        } catch (Throwable failureOnScreen) {
            output.print(captured.toString(StandardCharsets.UTF_8));
            if (screenshot != null) {
                try {
                    ImageIO.write(paint(frame), "png", Path.of(screenshot + ".failed.png").toFile());
                } catch (Exception screenshotFailure) {
                    failureOnScreen.addSuppressed(screenshotFailure);
                }
            }
            throw failureOnScreen;
        } finally {
            SwingUtilities.invokeAndWait(
                    () -> frame.dispatchEvent(new WindowEvent(frame, WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if (app.isAlive() || failure.get() != null)
            throw new AssertionError("Guest shell did not close cleanly", failure.get());
        String prefix = "boot-guest-shell-doc ";
        String proof = captured.toString(StandardCharsets.UTF_8)
                               .lines()
                               .filter(s -> s.startsWith(prefix))
                               .findFirst()
                               .orElseThrow(() -> new AssertionError("Guest DolDoc not verified"));
        String transcript = new String(
                Base64.getDecoder().decode(proof.substring(prefix.length())), StandardCharsets.UTF_8);
        if (combined) {
            String welcome =
                    "\n\nPublic Domain Operating System\n\nHelp & Index, Quick Start: Cmd line, Aiwnios Help Guide\n\n";
            // Stock games may call DocClear. Only the plain startup test keeps the original document.
            if (args[0].equals("--combined")) {
                if (!transcript.startsWith(welcome + "T:/>"))
                    throw new AssertionError(
                            "Welcome and prompt do not share the same DolDoc: " + transcript);
                transcript = transcript.substring(welcome.length()).replaceAll("(?m)^T:/>", ">");
            }
        }
        if (jobs) {
            output.println("QUEUE_TRACE\n" + transcript + "END_QUEUE_TRACE");
            if (!transcript.contains("=85\n") || !transcript.contains("=51\n")
                    || (ap && !transcript.contains("=88\n"))
                    || transcript.lines().filter(line -> line.startsWith("Compiler:")).count() != (ap ? 7 : 5)
                    || transcript.lines()
                                    .filter(line
                                            -> line.startsWith("Compiler: Unknown or expired JobQue request"))
                                    .count()
                            != (ap ? 3 : 1)
                    || !transcript.contains("Compiler: Wrong HolyC callback signature")
                    || !transcript.contains("Compiler: JobQue requires an active guest CPU")
                    || !transcript.contains("Compiler: Expected a live application payload")
                    || !transcript.contains("Compiler: Guest job callback failed"))
                throw new AssertionError("Unexpected job queue result: " + transcript);
        } else if (links) {
            output.println("DESKTOP_TRACE\n" + transcript + "END_DESKTOP_TRACE");
            if (!transcript.contains("=85\n") || !transcript.contains("=51\n")
                    || transcript.lines().filter(line -> line.startsWith("Compiler:")).count() != 5
                    || !transcript.contains("Compiler: Application record cannot enter native host code")
                    || !transcript.contains("Compiler: Desktop PIXEL:")
                    || !transcript.contains("Compiler: Desktop SCROLL:")
                    || !transcript.contains("Compiler: Bounded guest: Address outside guest region")
                    || !transcript.contains("Compiler: Bounded guest: Unknown guest record"))
                throw new AssertionError("Unexpected desktop link recovery: " + transcript);
        } else if (tic || checkBreak) {
            if (transcript.contains("Compiler:") || !transcript.contains("=51\n")
                    || transcript.lines().filter(line -> line.equals("Except: 0x6b61657242")).count() != 1)
                throw new AssertionError("Unexpected Ctrl+Alt+C transcript: " + transcript);
        } else if (collision || herd || varoom) {
            if (transcript.contains("Compiler:") || transcript.contains("Except:")
                    || !transcript.contains("=51"))
                throw new AssertionError(
                        "Stock game did not cleanly return to its original shell: " + transcript);
        } else if (grPrint) {
            if (!transcript.contains("=51\n") || !transcript.contains("=72\n") || !transcript.contains("=1\n")
                    || !transcript.contains("binary 101 then   7.250") || transcript.contains("Compiler:")
                    || transcript.lines()
                                    .filter(line -> line.equals("HolyC throw (0x746e697250727453)"))
                                    .count()
                            != 1)
                throw new AssertionError("Unexpected GrPrint transcript: " + transcript);
        } else if (audio) {
            if (transcript.lines().filter(line -> line.startsWith("Compiler:")).count() != 1
                    || !transcript.contains("Compiler: Invalid HolyC score") || !transcript.contains("=51\n"))
                throw new AssertionError("HolyC audio did not return to its original shell: " + transcript);
        } else if (clock) {
            if (transcript.contains("Compiler:") || !transcript.contains("=85\n"))
                throw new AssertionError("Guest deadline did not advance: " + transcript);
        } else if (restore) {
            if (transcript.contains("Compiler:") || !transcript.contains("=51\n"))
                throw new AssertionError("Talons score was not restored: " + transcript);
        } else if (talons || restart) {
            if (transcript.contains("Compiler:") || !transcript.contains("=1\n")
                    || !transcript.contains("=51\n"))
                throw new AssertionError(
                        "Stock Talons did not handle turn/exit and recover its shell: " + transcript);
        } else if (!transcript.matches(">95-10;\\n[0-9.]+s ans=0x00000055=85\\n"
                           + ">1 \\+ ;\\nCompiler: HolyC parser rejected source\\n"
                           + ">99-27;\\n[0-9.]+s ans=0x00000048=72\\n>\\n"))
            throw new AssertionError("Unexpected contents in the live guest DolDoc: " + transcript);
        if (combined
                && !captured.toString(StandardCharsets.UTF_8).contains("boot-guest-startup 18 3 1 2 78 58"))
            throw new AssertionError("Original formatted document was not verified in the shell process");
        if (combined)
            output.println("guest-desktop-complete welcome pixels and shell answer in the same framebuffer");
        if (ap)
            output.println(
                    "AP Spawn and 32 remote JobQue round trips returned 88; 4200 auto-free jobs and stale handles verified");
        if (jobs)
            output.println(
                    "Stock JobQue on Adam returned 85; FIFO, scan, auto-free, fault and recovery returned 51");
        else if (links)
            output.println("Desktop AIR links verified, rejected invalid arguments, prompt returned 51");
        else if (herd)
            output.println(
                    "Stock RawHide OK dialog, moving cattle, physical Escape returned to prompt; answer 51");
        else if (tic)
            output.println(
                    "Stock TicTacToe committed X and O via mouse; Ctrl+Alt+C returned to prompt; answer 51");
        else if (checkBreak)
            output.println("Focused Ctrl+Alt+C caught once in guest; answer 51");
        else if (collision)
            output.println("stock-collision physical Escape restored the shell; answer 51");
        else if (grPrint)
            output.println(
                    "GrPrint drew literal and mixed-argument text, and recovered from a malformed call");
        else if (audio)
            output.println("stock HolyC Beep, Play, mute state and invalid-score recovery verified");
        else if (clock)
            output.println("stock-talons 25 ms deadline advanced without Refresh");
        else if (restore)
            output.println("stock-talons score restored in a fresh JVM");
        else if (restart)
            output.println("stock-talons restart passed");
        else if (talons)
            output.println("stock-talons physical Right updated roll; Escape restored shell; answer 51");
        else if (varoom)
            output.println("stock-varoom physical Escape restored shell; answer 51");
        else
            output.println(
                    "guest-shell-window physical 95-10; -> original HolyC answer 85, diagnostic, then answer 72 in visible guest pixels");
    }
}
