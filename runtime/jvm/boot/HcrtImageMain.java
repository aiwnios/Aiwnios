import aiwnios.runtime.HcrtDolDoc;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/** Runs only the captured JVM boot image. Never loads a native compiler. */
public final class HcrtImageMain {
    private static byte[] read(String name) throws IOException {
        try (var in = HcrtImageMain.class.getResourceAsStream("/boot/" + name)) {
            if (in == null)
                throw new IOException("Missing JVM boot resource " + name);
            return in.readAllBytes();
        }
    }

    public static void main(String[] args) throws Exception {
        // The build probe also emits partial images. Only a packaged shell
        // has an interactive default; headless verification stays explicit.
        if (args.length == 0 && HcrtImageMain.class.getResource("/boot/guest-shell") != null)
            args = new String[] {HcrtImageMain.class.getResource("/boot/Start.DD") == null
                            ? "--guest-desktop-shell"
                            : "--guest-desktop-complete"};
        boolean selfTest = args.length == 0 || args.length == 1 && args[0].equals("--self-test");
        boolean prompt = args.length == 1 && args[0].equals("--prompt");
        boolean desktop = args.length == 1 && args[0].equals("--desktop");
        boolean terminalTest = args.length == 1 && args[0].equals("--terminal-test");
        boolean editor = args.length == 1 && args[0].equals("--guest-desktop-doldoc");
        boolean combined = args.length == 1 && args[0].equals("--guest-desktop-complete");
        boolean welcome = combined || args.length == 1 && args[0].equals("--guest-desktop-start");
        boolean shell = combined || args.length == 1 && args[0].equals("--guest-desktop-shell");
        boolean localFile = args.length == 2 && args[0].equals("--guest-desktop-open");
        boolean graphicsWindow = localFile || welcome || shell || editor
                || args.length == 1 && args[0].equals("--guest-desktop");
        if (!selfTest && !prompt && !desktop && !terminalTest && !graphicsWindow)
            throw new IllegalArgumentException(
                    "Expected --self-test, --prompt, --desktop, --terminal-test, --guest-desktop, --guest-desktop-doldoc, --guest-desktop-start, --guest-desktop-shell, --guest-desktop-complete, or --guest-desktop-open PATH.DD");
        if (graphicsWindow && HcrtImageMain.class.getResource("/boot/graphics") == null)
            throw new IllegalArgumentException("This image has no compiled HolyC graphics");
        if (shell && HcrtImageMain.class.getResource("/boot/guest-shell") == null)
            throw new IllegalArgumentException("This image has no compiled HolyC desktop shell");
        if ((welcome || localFile) && HcrtImageMain.class.getResource("/boot/Start.DD") == null)
            throw new IllegalArgumentException(
                    "This image has no compiled formatted DolDoc reader; build with --welcome");
        if ((editor || welcome || shell || localFile)
                && HcrtImageMain.class.getResource("/boot/doldoc") == null)
            throw new IllegalArgumentException("This image has no compiled DolDoc");
        System.setProperty("hcrt.graphicsWindow", Boolean.toString(graphicsWindow));
        System.setProperty("hcrt.graphicsDoc", Boolean.toString(editor));
        System.setProperty("hcrt.graphicsShell", Boolean.toString(shell));
        System.setProperty("hcrt.graphicsWelcome", Boolean.toString(welcome));
        System.setProperty("hcrt.doldocWelcomeProof",
                Boolean.toString(selfTest && HcrtImageMain.class.getResource("/boot/Start.DD") != null));
        if ((desktop || terminalTest) && HcrtImageMain.class.getResource("/boot/terminal") == null)
            throw new IllegalArgumentException("This image has no desktop terminal");
        if (desktop || terminalTest)
            System.setProperty("hcrt.terminal", desktop ? "desktop" : "headless");
        else
            System.clearProperty("hcrt.terminal");
        if (prompt && HcrtImageMain.class.getResource("/boot/prompt") == null)
            throw new IllegalArgumentException("This image has no compiled HolyC prompt");
        System.setProperty("hcrt.prompt", Boolean.toString(prompt));
        String[] entry = new String(read("arguments"), StandardCharsets.UTF_8).split("\n");
        if (entry.length != 18 && entry.length != 19)
            throw new IllegalStateException("Boot image requires the captured startup entry list");
        System.setProperty(
                "hcrt.compilerRecords", new String(read("compiler-records"), StandardCharsets.UTF_8).strip());
        try (var in = HcrtImageMain.class.getResourceAsStream("/boot/keyboard-record")) {
            if (in != null)
                System.setProperty(
                        "hcrt.keyboardRecord", new String(in.readAllBytes(), StandardCharsets.UTF_8).strip());
            else
                System.clearProperty("hcrt.keyboardRecord");
        }
        try (var in = HcrtImageMain.class.getResourceAsStream("/boot/mouse-record")) {
            if (in != null)
                System.setProperty(
                        "hcrt.mouseRecord", new String(in.readAllBytes(), StandardCharsets.UTF_8).strip());
            else
                System.clearProperty("hcrt.mouseRecord");
        }
        System.setProperty(
                "hcrt.kmain", Boolean.toString(HcrtImageMain.class.getResource("/boot/kmain") != null));
        System.setProperty(
                "hcrt.graphics", Boolean.toString(HcrtImageMain.class.getResource("/boot/graphics") != null));
        System.setProperty("hcrt.doldoc",
                Boolean.toString(selfTest && HcrtImageMain.class.getResource("/boot/doldoc") != null));
        Path manifest = Files.createTempFile("aiwnios-jvm-image-", ".txt");
        try (var viewer = localFile ? HcrtDolDoc.openLocalFile(Path.of(args[1])) : null) {
            Files.write(manifest, read("tables.txt"));
            entry[14] = manifest.toString();
            HcrtStaticStartup.main(entry);
        } finally {
            Files.deleteIfExists(manifest);
        }
    }
}
