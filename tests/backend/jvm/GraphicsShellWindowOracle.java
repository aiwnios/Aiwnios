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
    private static final long PROMPT=0x000c18306030180cL, EQ=0x0000007e007e0000L;
    private static final long EIGHT=0x003c66663c66663cL, FIVE=0x003c6660603e067eL;
    private static final long NINE=0x001c30607c66663cL, DASH=0x000000007e000000L;
    private static final long ONE=0x007e181818181c18L, ZERO=0x003c666e7e76663cL;

    private static final long SEVEN=0x000c0c0c1830607eL, TWO=0x007e0c183060663cL;
    private static final long CAPITAL_C=0x003c66060606663cL;

    private static void press(Robot keyboard,int... keys) {
        for(int key:keys) {
            keyboard.keyPress(key);
            keyboard.keyRelease(key);
        }
    }

    private static long glyph(BufferedImage image,int col,int row) {
        long shape=0;
        int background=image.getRGB(col*8,row*8);
        for(int y=0;y<8;y++) for(int x=0;x<8;x++)
            if(image.getRGB(col*8+x,row*8+y)!=background) shape|=1L<<(y*8+x);
        return shape;
    }

    private static boolean contains(BufferedImage image,long... expected) {
        if(image.getWidth()!=640||image.getHeight()!=480) return false;
        for(int y=4;y<=26;y++) for(int x=28;x+expected.length<=79;x++) {
            boolean matches=true;
            for(int i=0;i<expected.length;i++) if(glyph(image,x+i,y)!=expected[i]) {
                matches=false;
                break;
            }
            if(matches) return true;
        }
        return false;
    }

    private static boolean welcomeVisible(BufferedImage image) {
        if(image.getWidth()!=640||image.getHeight()!=480) return false;
        int glyphPixels=0;
        for(int y=8;y<28;y++) for(int x=180;x<460;x++)
            if(image.getRGB(x,y)!=image.getRGB(0,y)) glyphPixels++;
        return glyphPixels>40;
    }

    private static BufferedImage paint(JFrame frame) throws Exception {
        var result=new AtomicReference<BufferedImage>();
        SwingUtilities.invokeAndWait(()->{
            var panel=frame.getContentPane();
            var img=new BufferedImage(panel.getWidth(),panel.getHeight(),BufferedImage.TYPE_INT_RGB);
            var g=img.createGraphics();
            try {panel.paint(g);} finally {g.dispose();}
            result.set(img);
        });
        return result.get();
    }

    private static BufferedImage await(JFrame frame, AtomicReference<Throwable> error,
                                       Predicate<BufferedImage> condition,String message) throws Exception {
        long end=System.nanoTime()+TimeUnit.SECONDS.toNanos(12);
        do {
            if(error.get()!=null) throw new AssertionError("Guest shell failed",error.get());
            BufferedImage image=paint(frame);
            if(condition.test(image)) return image;
            Thread.sleep(25);
        } while (System.nanoTime()-end<0);
        throw new AssertionError(message);
    }

    public static void main(String[] args) throws Exception {
        boolean combined=args.length>0 && args[0].equals("--combined");
        String screenshot=args.length>(combined?1:0)?args[combined?1:0]:null;
        System.setProperty("hcrt.graphicsShellVerify","true");
        var failure=new AtomicReference<Throwable>();
        var output=System.out;
        var captured=new ByteArrayOutputStream();
        var app=Thread.ofPlatform().daemon().start(()->{
            try(var capture=new PrintStream(captured)) {
                System.setOut(capture);
                HcrtImageMain.main(new String[]{combined?"--guest-desktop-complete":"--guest-desktop-shell"});
            } catch(Throwable t) {failure.set(t);}
            finally {System.setOut(output); output.print(captured);}
        });
        var window=new AtomicReference<JFrame>();
        long deadline=System.nanoTime()+TimeUnit.SECONDS.toNanos(15);
        while(window.get()==null && failure.get()==null && System.nanoTime()-deadline<0) {
            SwingUtilities.invokeAndWait(()->{
                for(Window w:Window.getWindows())
                    if(w instanceof JFrame f && f.isShowing() && f.getTitle().equals("Aiwnios HolyC shell"))
                        window.set(f);
            });
            Thread.sleep(25);
        }
        JFrame frame=window.get();
        if(frame==null) throw new AssertionError("Verified shell window did not appear",failure.get());
        try {
            var first=await(frame,failure,img->contains(img,PROMPT) && (!combined || welcomeVisible(img)),
                "Original CmdLinePmt glyph not drawn in the guest framebuffer");
            if(contains(first,EQ,EIGHT,FIVE)) throw new AssertionError("Fixture answer already visible");
            var bounds=new AtomicReference<Rectangle>();
            SwingUtilities.invokeAndWait(()->{
                var panel=frame.getContentPane();
                bounds.set(new Rectangle(panel.getLocationOnScreen(),panel.getSize()));
                if(panel.getComponentCount()!=0) throw new AssertionError("Unexpected host terminal widget");
            });
            var area=bounds.get();
            Robot keyboard=new Robot();
            keyboard.setAutoDelay(75);
            keyboard.mouseMove(area.x+250,area.y+45);
            keyboard.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            keyboard.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            press(keyboard,KeyEvent.VK_9,KeyEvent.VK_5,KeyEvent.VK_MINUS,KeyEvent.VK_1,KeyEvent.VK_0,
                KeyEvent.VK_9,KeyEvent.VK_BACK_SPACE,KeyEvent.VK_SEMICOLON);
            await(frame,failure,img->contains(img,NINE,FIVE,DASH,ONE,ZERO),
                  "Physical keyboard input not echoed in the guest DolDoc");
            press(keyboard,KeyEvent.VK_ENTER);
            await(frame,failure,img->contains(img,EQ,EIGHT,FIVE) && (!combined || welcomeVisible(img)),
                "Expected =85 glyphs were not drawn in the guest framebuffer");
            press(keyboard,KeyEvent.VK_1,KeyEvent.VK_SPACE);
            keyboard.keyPress(KeyEvent.VK_SHIFT);
            press(keyboard,KeyEvent.VK_EQUALS);
            keyboard.keyRelease(KeyEvent.VK_SHIFT);
            press(keyboard,KeyEvent.VK_SPACE,KeyEvent.VK_SEMICOLON,KeyEvent.VK_ENTER);
            await(frame,failure,img->contains(img,CAPITAL_C),
                "Original guest compiler did not draw its error");
            press(keyboard,KeyEvent.VK_9,KeyEvent.VK_9,KeyEvent.VK_MINUS,KeyEvent.VK_2,
                KeyEvent.VK_7,KeyEvent.VK_SEMICOLON,KeyEvent.VK_ENTER);
            var image=await(frame,failure,img->contains(img,EQ,SEVEN,TWO) && (!combined || welcomeVisible(img)),
                "Expected =72 glyphs after recovery in the same guest task");
            if(screenshot!=null) ImageIO.write(image,"png",Path.of(screenshot).toFile());
        } catch(Throwable failureOnScreen) {
            if(screenshot!=null) {
                try {ImageIO.write(paint(frame),"png",Path.of(screenshot+".failed.png").toFile());}
                catch(Exception screenshotFailure) {failureOnScreen.addSuppressed(screenshotFailure);}
            }
            throw failureOnScreen;
        } finally {
            SwingUtilities.invokeAndWait(()->frame.dispatchEvent(new WindowEvent(frame,WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if(app.isAlive() || failure.get()!=null) throw new AssertionError("Guest shell did not close cleanly",failure.get());
        String prefix="boot-guest-shell-doc ";
        String proof=captured.toString(StandardCharsets.UTF_8).lines().filter(s->s.startsWith(prefix))
            .findFirst().orElseThrow(()->new AssertionError("Guest DolDoc not verified"));
        String transcript=new String(Base64.getDecoder().decode(proof.substring(prefix.length())),StandardCharsets.UTF_8);
        if(!transcript.matches(">95-10;\\n[0-9.]+s ans=0x00000055=85\\n"
                +">1 \\+ ;\\nCompiler: HolyC parser rejected source\\n"
                +">99-27;\\n[0-9.]+s ans=0x00000048=72\\n>\\n"))
            throw new AssertionError("Unexpected contents in the live guest DolDoc: "+transcript);
        if(combined && !captured.toString(StandardCharsets.UTF_8).contains("boot-doldoc-open 17 3 3F68CE431B80E93B"))
            throw new AssertionError("Original formatted document was not verified in the shell process");
        if(combined) output.println("guest-desktop-complete welcome pixels and shell answer in the same framebuffer");
        output.println("guest-shell-window physical 95-10; -> original HolyC answer 85, diagnostic, then answer 72 in visible guest pixels");
    }
}
