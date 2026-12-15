package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.awt.image.DataBufferInt;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.VarHandle;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HexFormat;
import java.util.List;

/** Java host for the original HolyC graphics code, not a desktop renderer. */
public final class HcrtGraphics implements AutoCloseable {
    private static final ValueLayout.OfLong LONG=ValueLayout.JAVA_LONG_UNALIGNED;
    private static final ValueLayout.OfInt INT=ValueLayout.JAVA_INT_UNALIGNED;
    private static final ValueLayout.OfShort SHORT=ValueLayout.JAVA_SHORT_UNALIGNED;
    private static final ValueLayout.OfByte BYTE=ValueLayout.JAVA_BYTE;
    private static final int WIDTH=640,HEIGHT=480;
    private static final ThreadLocal<HcrtGraphics> ACTIVE=new ThreadLocal<>();
    private final Arena arena=Arena.ofShared();
    private final Class<?> guest=Class.forName("HcrtCompiledGraphics");
    private final DataHeap heap=DataHeap.currentOwner();
    private final MemorySegment gr,winmgr,stdPalette,currentPalette,manager,drawTask,ode,setPalette;
    private final MemorySegment oldMouse,clickOrigin,music,autoComplete,menuEntry,printable;
    private GuestWindow desktop;
    private HcrtDolDoc.EditorSession editor;
    private HcrtDolDoc.ShellSession shell;
    private final List<NativeCalls.Registration> registrations=new ArrayList<>();
    private final long cpuBytes, taskBytes;
    private final long adam=HcrtCompilerStartup.adamField();
    private final long cpuAddress=HcrtKeyboard.cpu(), countAddress=HcrtKeyboard.counts(), focusCell=HcrtKeyboard.focus();

    private HcrtGraphics() throws Exception {
        try {
            var bytes=guest.getMethod("GraphicsBytes",long.class);
            gr=arena.allocate((long)bytes.invoke(null,0L),8);
            winmgr=arena.allocate((long)bytes.invoke(null,1L),8);
            long paletteBytes=(long)bytes.invoke(null,2L);
            if (paletteBytes!=128) throw new IllegalStateException("Unexpected HolyC palette ABI");
            stdPalette=arena.allocate(paletteBytes,8);
            currentPalette=arena.allocate(paletteBytes,8);
            manager=arena.allocate(8,8);
            drawTask=arena.allocate(8,8);
            ode=arena.allocate(8,8);
            setPalette=arena.allocate(8,8);
            cpuBytes=(long)bytes.invoke(null,3L);
            taskBytes=(long)bytes.invoke(null,4L);
            oldMouse=arena.allocate((long)bytes.invoke(null,5L),8);
            clickOrigin=arena.allocate((long)bytes.invoke(null,6L),8);
            music=arena.allocate((long)bytes.invoke(null,7L),8);
            autoComplete=arena.allocate((long)bytes.invoke(null,8L),8);
            menuEntry=arena.allocate(Long.BYTES,Long.BYTES);
            printable=arena.allocate(16L*Integer.BYTES,Integer.BYTES);
            if (cpuBytes!=64L*272) throw new IllegalStateException("Unexpected HolyC CPU ABI");
            register("PaletteSetStd",0);
            register("DCTransform",4);
            register("DCLighting",5);
            register("SCRoutine",1);
            register("GraphicsMenuOverlay",1);
        } catch (Exception | Error failure) {
            close();
            throw failure;
        }
    }

    private void register(String name,int arity) throws ReflectiveOperationException {
        Class<?>[] in=new Class<?>[arity];
        Arrays.fill(in,long.class);
        var target=MethodHandles.publicLookup().findStatic(guest,name,MethodType.methodType(void.class,in));
        registrations.add(NativeCalls.registerManaged(MethodHandles.filterReturnValue(target,
            MethodHandles.constant(long.class,0L)),"J".repeat(arity)+":J"));
    }

    private static HcrtGraphics active() {
        HcrtGraphics g=ACTIVE.get();
        if (g==null || DataHeap.currentOwner()!=g.heap)
            throw new IllegalStateException("No bound HolyC graphics host");
        return g;
    }

    private void invoke(String method) throws Exception { guest.getMethod(method).invoke(null); }
    private long inspect(long field) throws Exception {
        return (long)guest.getMethod("GraphicsInspect",long.class).invoke(null,field);
    }

    public static void run(HcrtTaskRuntime task,HcrtCompilerStartup compiler,GuestEnvironment environment,
                           GuestHostIO.Task adamIo,HcrtKeyboard keyboard,HcrtMouse mouse) throws Exception {
        if (ACTIVE.get()!=null) throw new IllegalStateException("Nested HolyC graphics host");
        try (var g=new HcrtGraphics();
             var strings=task.stringScope().registerModule(g.guest);
             var sources=compiler.registerModuleBlobs(g.guest)) {
            ACTIVE.set(g);
            try {
                g.invoke("InitCPUs");
                g.invoke("GraphicsLoadPalette");
                g.invoke("GraphicsInitOldMouse");
                g.invoke("GraphicsPrintableInit");
                g.invoke("GrInit1");
                g.invoke("GrInit2");
                g.invoke("GrSetUpTables");
                g.guest.getMethod("GraphicsInitManager",long.class).invoke(null,TaskContext.load(0,0xf0));
                g.invoke("GraphicsOpen");
                g.invoke("PaletteSetStd");
                String first=g.frame(environment.display());
                g.toggleFont(environment.display(),keyboard);
                try {
                    String second=g.frame(environment.display());
                    if (first.equals(second)) throw new AssertionError("Guest font input did not change actual pixels");
                    System.out.printf("boot-graphics-frame 0 %s%nboot-graphics-frame 1 %s%n",first,second);
                } finally { g.toggleFont(environment.display(),keyboard); }
                for (long i=0;i<9;i++)
                    System.out.printf("boot-graphics %d %d%n",i,g.inspect(i));
                long jobs=(long)g.guest.getMethod("GraphicsJobsCheck").invoke(null);
                if (jobs!=5) throw new AssertionError("Guest job queue did not deliver messages");
                System.out.printf("boot-graphics-jobs %d%n",jobs);
                if (Boolean.getBoolean("hcrt.doldoc")) HcrtDolDoc.verify(task,compiler,environment);
                if (g.inspect(11)!=1) throw new AssertionError("Graphics ran without original InitCPUs state");
                var menu=g.guest.getMethod("GraphicsMenuFixture",long.class,long.class);
                long menuStatus=(long)menu.invoke(null,1L,0L);
                if (menuStatus!=1 && menuStatus!=2)
                    throw new IllegalStateException("Boot menu requires an unused guest menu slot");
                try {
                    System.out.printf("boot-graphics-menu %s%n",g.menuDigest(menu));
                    boolean opening=Boolean.getBoolean("hcrt.graphicsWelcome");
                    if (!opening && Boolean.getBoolean("hcrt.doldocWelcomeProof"))
                        HcrtDolDoc.verifyWelcome(task,compiler,environment);
                    var reader=opening?HcrtDolDoc.bundledWelcome():HcrtDolDoc.localSource();
                    boolean editing=reader!=null || Boolean.getBoolean("hcrt.graphicsDoc");
                    boolean shell=Boolean.getBoolean("hcrt.graphicsShell");
                    try (var window = Boolean.getBoolean("hcrt.graphicsWindow")
                            ? GuestWindow.open(environment.display(),shell?"Aiwnios HolyC shell":reader!=null?reader.title():editing?"Aiwnios HolyC DolDoc":"Aiwnios native HolyC frame") : null;
                         var editor = editing?new HcrtDolDoc.EditorSession(task,compiler,environment,reader):null;
                         var terminal = shell && window!=null
                             ? new HcrtDolDoc.ShellSession(task,()->!window.closeRequested()) : null) {
                        g.editor=editor;
                        g.shell=terminal;
                        try { g.verifyScheduled(task,environment,adamIo,keyboard,mouse,window,first); }
                        finally {g.editor=null;g.shell=null;}
                    }
                } finally { menu.invoke(null,menuStatus==2?3L:0L,0L); }
            } finally { ACTIVE.remove(); }
        }
    }

    private void toggleFont(GuestDisplay display,HcrtKeyboard keyboard) throws Exception {
        long prior=HcrtKernel.currentFont();
        long scan=keyboard.keyScan('f',true);
        if (!display.postKey('f',scan) || display.drainInput(1)!=1)
            throw new IllegalStateException("Could not deliver the real font event");
        keyboard.pump();
        long word=DataHeap.calloc(8,0);
        if (word==0) throw new OutOfMemoryError("Graphics key result");
        try {
            if (keyboard.routeKeys(word,ignored->{})!=1 || HcrtKernel.currentFont()==prior)
                throw new AssertionError("HolyC keyboard did not swap the guest font");
        } finally { DataHeap.free(word); }
    }

    private String menuDigest(java.lang.reflect.Method menu) throws Exception {
        var dcNew=guest.getMethod("DCNew",long.class,long.class,long.class,long.class);
        long address=(long)dcNew.invoke(null,(long)WIDTH,(long)HEIGHT,0L,0L);
        try {
            guest.getMethod("DCFill",long.class,long.class).invoke(null,address,1L);
            long pixels=(long)menu.invoke(null,2L,address);
            if (pixels==0) throw new AssertionError("Original menu did not select File > Save");
            byte[] paletteIndices=heap.allocation(pixels).asSlice(0L,WIDTH*HEIGHT).toArray(BYTE);
            return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(paletteIndices));
        } finally { guest.getMethod("DCDel",long.class).invoke(null,address); }
    }

    private String frame(GuestDisplay display) throws Exception {
        invoke("GraphicsWriteSample");
        long old=display.frameNumber();
        guest.getMethod("WinMgrRenderFrame").invoke(null);
        if (display.frameNumber()!=old+1 || inspect(13)!=0)
            throw new IllegalStateException("Original window refresh did not present a frame");
        byte[] paletteIndices=heap.allocation(inspect(9)).asSlice(0L,WIDTH*HEIGHT).toArray(BYTE);
        int[] presented=((DataBufferInt)display.image().getRaster().getDataBuffer()).getData();
        for (int i=0;i<presented.length;i++) {
            long color=currentPalette.getAtIndex(LONG,paletteIndices[i]&15);
            int rgb=(int)((color>>>32)&65535)/257<<16 | (int)((color>>>16)&65535)/257<<8 | (int)(color&65535)/257;
            if (rgb!=presented[i]) throw new AssertionError("Presented color differs at pixel "+i);
        }
        return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(paletteIndices));
    }

    /** Run the original WinMgr bootstrap and frame service as a real scheduled
     * guest child, with the temporary fixture's task queue reaped on exit. */
    private void verifyScheduled(HcrtTaskRuntime task,GuestEnvironment environment,GuestHostIO.Task adamIo,
                                 HcrtKeyboard keyboard,HcrtMouse mouse,GuestWindow window,String expected) throws Exception {
        var scheduled=new ScheduledFrame(this,task,environment,adamIo,HcrtKernel.boundKernel(),keyboard,mouse,window);
        scheduled.run(expected);
    }

    private record ScheduledFrame(HcrtGraphics graphics,HcrtTaskRuntime task,GuestEnvironment environment,
                                  GuestHostIO.Task adamIo,HcrtKernel kernel,HcrtKeyboard keyboard,
                                  HcrtMouse mouse,GuestWindow window) {
        private static final long FS=0xf0;
        private static final MethodType ENTRY=MethodType.methodType(void.class,long.class);

        private static final class Verification {
            final long adam;
            long child,shell;
            int frames;
            long inputJobs, inputKinds;
            boolean finished;
            String hash;
            Verification(long adam) { this.adam=adam; }
        }

        void run(String expected) throws Exception {
            var check=new Verification(TaskContext.load(0,FS));
            try {
                var lookup=MethodHandles.lookup();
                var root=MethodHandles.insertArguments(lookup.findVirtual(ScheduledFrame.class,"launch",
                    ENTRY.insertParameterTypes(0,Verification.class)).bindTo(this),0,check);
                var manager=MethodHandles.insertArguments(lookup.findVirtual(ScheduledFrame.class,"render",
                    ENTRY.insertParameterTypes(0,Verification.class)).bindTo(this),0,check);
                var shell=graphics.shell==null ? null : MethodHandles.insertArguments(
                    lookup.findVirtual(ScheduledFrame.class,"shell",
                    ENTRY.insertParameterTypes(0,Verification.class)).bindTo(this),0,check);
                HcrtDynamicSpawn.runManaged(task,root,manager,shell);
                if (check.frames<1 || (window==null && check.frames!=1) || !expected.equals(check.hash) ||
                    TaskContext.load(0,FS)!=check.adam || graphics.manager.get(LONG,0)!=check.adam)
                    throw new AssertionError("Scheduled WinMgr did not present and restore the expected guest view: "+check.hash);
                System.out.printf("boot-graphics-manager %d %s%n",check.frames,check.hash);
                if (window!=null) System.out.printf("boot-graphics-input-jobs %d %d%n",check.inputJobs,check.inputKinds);
            } catch (Exception e) { throw e; }
            catch (Error e) { throw e; }
            catch (Throwable t) { throw new IllegalStateException("Scheduled window manager failed",t); }
        }

        private void launch(Verification check,long target) throws Throwable {
            long taskName=DataHeap.calloc(11,check.adam);
            if(taskName==0) throw new OutOfMemoryError("Window Mgr task name");
            try {
                task.data().allocation(taskName).setString(0,"Window Mgr");
                check.child=HcrtDynamicSpawn.spawn(target,0,taskName,-1,check.adam,0,task.runnableFlag());
                if (check.child==0 || check.child==check.adam)
                    throw new IllegalStateException("Window manager needs a separate live task");
                GuestScheduler.yieldTask();
                if (window!=null) {
                    try (var platform=environment.enter(adamIo); var core=kernel.enterWorker();
                         var keys=keyboard.enterWorker(); var pointer=mouse.enterWorker();
                         var editorScope=graphics.editor==null?null:graphics.editor.enter()) {
                        ACTIVE.set(graphics);
                        try {
                            if (graphics.editor!=null) graphics.editor.attach();
                            if (graphics.shell!=null) {
                                long name=DataHeap.calloc(16,check.adam);
                                if(name==0) throw new OutOfMemoryError("HolyC shell task name");
                                try {
                                    task.data().allocation(name).setString(0,"HolyC Shell");
                                    check.shell=HcrtDynamicSpawn.spawn(HcrtDynamicSpawn.shellTarget(),0,name,-1,
                                        check.adam,0,task.runnableFlag());
                                    if(check.shell==0) throw new IllegalStateException("Could not spawn guest shell");
                                } finally {DataHeap.free(name);}
                            }
                            long words=DataHeap.calloc(2*Long.BYTES,check.adam);
                            if (words==0) throw new OutOfMemoryError("Guest message arguments");
                            try {
                                var drain=graphics.guest.getMethod("GraphicsDrainJobs",long.class);
                                while (!window.closeRequested() && !check.finished) {
                                    environment.display().drainInput(128);
                                    observeJobs(check,(long)drain.invoke(null,words));
                                    Thread.sleep(25);
                                    GuestScheduler.yieldTask();
                                }
                                observeJobs(check,(long)drain.invoke(null,words));
                            } finally { DataHeap.free(words); }
                        } finally {
                            try {if (graphics.editor!=null) graphics.editor.detach();}
                            finally {ACTIVE.remove();}
                        }
                    }
                }
            } finally { DataHeap.free(taskName); }
        }

        private void shell(Verification check,long ignored) throws Throwable {
            if(TaskContext.load(0,FS)!=check.shell || ACTIVE.get()!=null)
                throw new IllegalStateException("Shell did not run as its own guest task");
            var io=environment.io().newTask(task.data(),'T');
            var terminal=graphics.shell;
            try(var platform=environment.enter(io); var core=kernel.enterWorker();
                var keys=keyboard.enterWorker(check.shell); var pointer=mouse.enterWorker();
                var doc=terminal.enter(); var strings=GuestStrings.enter(task.data())) {
                ACTIVE.set(graphics);
                terminal.registerStrings(strings);
                try {
                    terminal.attach();
                    try {
                        var prompt=Class.forName("aiwnios.runtime.PromptHost");
                        prompt.getMethod("runSession",GuestEnvironment.class,GuestTerminal.class)
                            .invoke(null,environment,terminal);
                        terminal.reportProof();
                    } finally {terminal.detach();}
                } finally {ACTIVE.remove();}
            }
        }

        private static void observeJobs(Verification check,long packed) {
            check.inputJobs+=packed&0xffffffffL;
            check.inputKinds|=packed>>>32;
        }

        private void render(Verification check,long ignored) throws Exception {
            if (TaskContext.load(0,FS)!=check.child || ACTIVE.get()!=null)
                throw new IllegalStateException("Window manager was not selected as its own task");
            var io=environment.io().newTask(task.data(),'T');
            try (var platform=environment.enter(io); var core=kernel.enterWorker();
                 var keys=keyboard.enterWorker(check.child); var pointer=mouse.enterWorker();
                 var editorScope=graphics.editor==null?null:graphics.editor.enter()) {
                ACTIVE.set(graphics);
                try {
                    long visible=(long)graphics.guest.getMethod("GraphicsSpawnedSetup",long.class).invoke(null,check.adam);
                    try {
                        if (graphics.inspect(12)!=1) throw new AssertionError("Original WinMgr startup did not bind the task");
                        check.hash=graphics.frame(environment.display());
                        check.frames++;
                        if (window!=null) {
                            long startFrame=environment.display().frameNumber();
                            graphics.desktop=window;
                            try {
                                graphics.invoke("WinMgrTaskLoop");
                                throw new IllegalStateException("Original WinMgrTaskLoop returned unexpectedly");
                            } catch (java.lang.reflect.InvocationTargetException failure) {
                                if (!(failure.getCause() instanceof DesktopClosed)) throw failure;
                            } finally {
                                graphics.desktop=null;
                                check.frames+=Math.toIntExact(environment.display().frameNumber()-startFrame);
                            }
                        }
                    } finally {
                        graphics.guest.getMethod("GraphicsSpawnedCleanup",long.class,long.class)
                            .invoke(null,check.adam,visible);
                    }
                } finally {
                    check.finished=true;
                    ACTIVE.remove();
                }
            }
        }
    }

    // Only graphics-owned storage and scoped DataHeap blocks can enter these host APIs.
    private MemorySegment span(long address) {
        for (MemorySegment s : new MemorySegment[]{gr,winmgr,stdPalette,currentPalette,manager,drawTask,ode,setPalette,oldMouse,clickOrigin,music,autoComplete,menuEntry,printable}) {
            long off=address-s.address();
            if (Long.compareUnsigned(off,s.byteSize())<0) return s.asSlice(off);
        }
        var mouse=HcrtMouse.stateTail(address);
        return mouse!=null?mouse:heap.allocationTail(address);
    }

    private MemorySegment required(long address,long size) {
        var s=span(address);
        if (s==null) throw new IllegalArgumentException("Unowned guest graphics address");
        return s.asSlice(0,size);
    }

    private byte[] cString(long address) {
        var blob=ModuleBlobs.readCString(guest,address);
        if (blob!=null) return blob;
        var span=span(address);
        if (span!=null) {
            for (long i=0,n=Math.min(span.byteSize(),1L<<20);i<n;i++)
                if (span.get(BYTE,i)==0) return span.asSlice(0,i).toArray(BYTE);
        }
        throw new IllegalArgumentException("Invalid guest graphics string");
    }

    public static long graphics() { return active().gr.address(); }
    public static long winmgr() { return active().winmgr.address(); }
    public static long oldMouse() { return active().oldMouse.address(); }
    public static long clickOrigin() { return active().clickOrigin.address(); }
    public static long music() { return active().music.address(); }
    public static long autoComplete() { return active().autoComplete.address(); }
    public static long menuEntry() { return active().menuEntry.address(); }
    public static long printable() { return active().printable.address(); }
    public static long stdPalette() { return active().stdPalette.address(); }
    public static long currentPalette() { return active().currentPalette.address(); }
    public static long manager() { return active().manager.address(); }
    public static long drawingTask() { return active().drawTask.address(); }
    public static long odeFactor() { return active().ode.address(); }
    public static long setStdPalette() { return active().setPalette.address(); }
    public static long PaletteSetStd() { return active().registrations.get(0).handle(); }
    public static long DCTransform() { return active().registrations.get(1).handle(); }
    public static long DCLighting() { return active().registrations.get(2).handle(); }
    public static long SCRoutine() { return active().registrations.get(3).handle(); }
    public static long GraphicsMenuOverlay() { return active().registrations.get(4).handle(); }

    // The ordered startup probe holds target_fps immediately before cnts.
    public static long counts() { return active().countAddress; }
    public static long cpu() { return active().cpuAddress; }
    public static long adamField() { return active().adam; }
    public static long focus() { return active().focusCell; }
    public static long targetFps() { return counts()-Long.BYTES; }
    public static long defineList(long name,long data) throws Exception { return HcrtCompilerStartup.defineList(name,data); }
    public static long isValidPtr(long address) {
        var g=active();
        if (address==0) return 0;
        try { return g.heap.allocation(address).byteSize()>=g.taskBytes ? 1 : 0; }
        catch(IllegalArgumentException notLive) { return 0; }
    }
    public static void free(long address) { if(address!=0) DataHeap.free(address); }
    public static long memSet(long dst,long value,long size) {
        var g=active();
        if (dst==g.cpuAddress && size==g.cpuBytes && value==0) {
            for (long at=0;at<size;at+=8) NativeMemory.store(dst+at,0,8);
        } else g.required(dst,size).fill((byte)value);
        return dst;
    }
    public static long memSetU16(long dst,long value,long count) {
        var s=active().required(dst,Math.multiplyExact(count,2));
        for(long i=0;i<count;i++) s.setAtIndex(SHORT,i,(short)value);
        return dst;
    }
    public static long memSetU32(long dst,long value,long count) {
        var s=active().required(dst,Math.multiplyExact(count,4));
        for(long i=0;i<count;i++) s.setAtIndex(INT,i,(int)value);
        return dst;
    }
    public static long memCpy(long dst,long src,long count) {
        var g=active();
        var target=g.required(dst,count);
        var source=g.span(src);
        if (source!=null) MemorySegment.copy(source,0,target,0,count);
        else {
            var bytes=ModuleBlobs.readBytes(g.guest,src,Math.toIntExact(count));
            if (bytes==null) throw new IllegalArgumentException("Unowned guest graphics MemCpy source");
            MemorySegment.copy(MemorySegment.ofArray(bytes),0,target,0,count);
        }
        return dst;
    }
    public static long strCmp(long a,long b) {
        var g=active();
        return Arrays.compareUnsigned(g.cString(a),g.cString(b));
    }
    public static double seconds() { return GuestHostIO.ticksMicros()/1_000_000.0; }
    public static double lowPass(double rate,double prior,double sample,double dt) {
        double f=Math.exp(-rate*dt);
        return prior*f+sample*(1.0-f);
    }
    public static void pause() { VarHandle.fullFence(); Thread.onSpinWait(); }
    public static long isCmdLineMode2() { return 0; }
    public static void termSize(long cols,long rows) { textMode(); }
    public static void setTerminalSize(long cols,long rows) { textMode(); }
    public static void textMode() { throw new UnsupportedOperationException("Native TUI presenter not used in Java graphics"); }
    public static void unsupportedExit() {
        throw new UnsupportedOperationException("Guest job Exit is not bound to this graphics service");
    }
    public static long unsupportedCommand(long source) {
        throw new UnsupportedOperationException("Guest job string compilation has no graphics binding");
    }
    private static final class DesktopClosed extends RuntimeException {
        DesktopClosed() { super(null,null,false,false); }
    }

    public static void desktopPoll() {
        var desktop=active().desktop;
        if (desktop!=null && desktop.closeRequested()) throw new DesktopClosed();
    }

    public static long strLen(long address) { return active().cString(address).length; }
    public static long strCpy(long destination,long source) {
        var current=active();
        byte[] bytes=current.cString(source);
        var target=current.required(destination,bytes.length+1L);
        MemorySegment.copy(MemorySegment.ofArray(bytes),0,target,0,bytes.length);
        target.set(BYTE,bytes.length,(byte)0);
        return destination;
    }
    public static long unsupportedKill(long task,long wait,long breakOnly) {
        throw new UnsupportedOperationException("Closing a guest window task is not yet bound");
    }
    public static long recalcDocument(long document,long flags) throws Exception {
        var g=active();
        if(g.editor!=null && g.editor.owns(document)) return g.editor.recalc(document,flags);
        if(g.shell!=null && g.shell.owns(document)) return g.shell.recalc(document,flags);
        throw new UnsupportedOperationException("Cursor layout is not loaded for this guest DolDoc");
    }

    public static void unsupportedMedia() {
        throw new UnsupportedOperationException("Guest screen recording and song playback are not loaded");
    }
    public static void drawDocument(long task) throws Exception {
        var g=active();
        if (g.editor==null && g.shell==null) throw new UnsupportedOperationException("DolDoc graphics not loaded");
        if(g.editor!=null) g.editor.paint(task);
        if(g.shell!=null) g.shell.paint(task);
    }
    public static long sampleEnabled() {
        var g=active();
        return (g.editor==null || !g.editor.attached()) && (g.shell==null || !g.shell.attached())?1:0;
    }
    public static void focusInput(long code,long first,long second) throws Exception {
        var editor=active().editor;
        if(editor!=null) editor.deliver(code,first,second);
    }
    public static void unsupportedOde(long task) { throw new UnsupportedOperationException("Nonempty guest ODEs not loaded"); }
    public static void unsupportedCpu(long callback,long cpu,long index) {
        throw new UnsupportedOperationException("This Java guest has only CPU zero");
    }
    public static void fail(long tag,long noLog) { throw new IllegalStateException("HolyC graphics exception "+Long.toHexString(tag)); }
    @Override public void close() {
        for (var registration:registrations) registration.close();
        arena.close();
    }
}
