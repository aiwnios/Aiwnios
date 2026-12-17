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

    private static void printHelp() {
        System.out.println("""
                Usage: aiwnios [options] [file.DD]
                  -h, --help             Show this help message
                  -t <dir>               Specify the T: boot drive (default: current directory, or bundled drive if present)
                  -c                     Run in command line mode (HolyC prompt)
                  -d, --user-debugger    Accepted for CLI parity with native aiwnios
                  -F, --fast-fail        Accepted for CLI parity with native aiwnios
                  -6, --60fps            Accepted for CLI parity with native aiwnios
                  -s, --sound            Accepted for CLI parity with native aiwnios
                  -g, --grab-focus       Accepted for CLI parity with native aiwnios
                  -V, --verify-code      Accepted for CLI parity with native aiwnios""");
    }

    public static void main(String[] args) throws Exception {
        boolean selfTest = false;
        boolean prompt = false;
        boolean desktop = false;
        boolean terminalTest = false;
        boolean editor = false;
        boolean combined = false;
        boolean welcome = false;
        boolean shell = false;
        boolean localFile = false;
        boolean graphicsOnly = false;
        Path bootDir = null;
        Path openPath = null;

        for (int i = 0; i < args.length; i++) {
            String a = args[i];
            if (a.equals("-h") || a.equals("--help")) {
                printHelp();
                return;
            } else if (a.equals("-t")) {
                if (i + 1 >= args.length)
                    throw new IllegalArgumentException("-t requires a directory argument");
                bootDir = Path.of(args[++i]);
            } else if (a.startsWith("-t") && a.length() > 2) {
                bootDir = Path.of(a.substring(2));
            } else if (a.equals("--user-debugger") || a.equals("--fast-fail") || a.equals("--60fps")
                    || a.equals("--sound") || a.equals("--grab-focus") || a.equals("--verify-code")) {
                // Native CLI parity no-ops on JVM.
            } else if (a.equals("--self-test")) {
                selfTest = true;
            } else if (a.equals("--prompt")) {
                prompt = true;
            } else if (a.equals("--desktop")) {
                desktop = true;
            } else if (a.equals("--terminal-test")) {
                terminalTest = true;
            } else if (a.equals("--guest-desktop")) {
                graphicsOnly = true;
            } else if (a.equals("--guest-desktop-doldoc")) {
                editor = true;
            } else if (a.equals("--guest-desktop-start")) {
                welcome = true;
            } else if (a.equals("--guest-desktop-shell")) {
                shell = true;
            } else if (a.equals("--guest-desktop-complete")) {
                combined = true;
            } else if (a.equals("--guest-desktop-open")) {
                if (i + 1 >= args.length)
                    throw new IllegalArgumentException("--guest-desktop-open requires a .DD path");
                localFile = true;
                openPath = Path.of(args[++i]);
            } else if (a.startsWith("-") && !a.startsWith("--") && a.length() > 1) {
                for (int j = 1; j < a.length(); j++) {
                    char ch = a.charAt(j);
                    switch (ch) {
                        case 'h' -> {
                            printHelp();
                            return;
                        }
                        case 'c' -> prompt = true;
                        case 't' -> {
                            if (j + 1 < a.length()) {
                                bootDir = Path.of(a.substring(j + 1));
                                j = a.length();
                            } else if (i + 1 < args.length) {
                                bootDir = Path.of(args[++i]);
                            } else {
                                throw new IllegalArgumentException("-t requires a directory argument");
                            }
                        }
                        case 'd', 'F', '6', 's', 'g', 'V' -> {}
                        default -> throw new IllegalArgumentException("Unknown option: -" + ch + " (use -h for help)");
                    }
                }
            } else if (!a.startsWith("-") && openPath == null) {
                localFile = true;
                openPath = Path.of(a);
            } else {
                throw new IllegalArgumentException("Unknown argument: " + a + " (use -h for help)");
            }
        }

        boolean explicitMode = selfTest || prompt || desktop || terminalTest || editor
                || combined || welcome || shell || localFile || graphicsOnly;
        if (!explicitMode) {
            if (HcrtImageMain.class.getResource("/boot/guest-shell") != null) {
                if (HcrtImageMain.class.getResource("/boot/Start.DD") == null)
                    shell = true;
                else
                    combined = true;
            } else {
                selfTest = true;
            }
        }
        welcome = welcome || combined;
        shell = shell || combined;
        boolean graphicsWindow = localFile || welcome || shell || editor || graphicsOnly;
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
        try (var viewer = localFile ? HcrtDolDoc.openLocalFile(openPath) : null;
                var explicitRoot = bootDir != null ? HcrtDolDoc.withBootDriveRoot(bootDir) : null;
                var bundledRoot = (bootDir == null && !localFile && !selfTest)
                        ? HcrtDolDoc.openBundledDriveIfPresent()
                        : null) {
            Files.write(manifest, read("tables.txt"));
            entry[14] = manifest.toString();
            HcrtStaticStartup.main(entry);
        } finally {
            Files.deleteIfExists(manifest);
        }
    }
}
