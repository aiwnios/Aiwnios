package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeMemory;
import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.UncheckedIOException;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.time.Clock;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.function.LongSupplier;

/**
 * JVM host bindings for Aiwnios's filesystem, terminal and clocks.
 * Mounts are explicit trusted host directories. Guest strings and I/O buffers
 * must be in a live guest allocation or frame, or a registered immutable module.
 */
public final class GuestHostIO implements AutoCloseable {
    private static final long FILE_LIMIT = 64L << 20;
    private static final int CSTRING_LIMIT = 1 << 20;
    private static final int HANDLE_LIMIT = 256;
    private static final ThreadLocal<Task> ACTIVE = new ThreadLocal<>();
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;
    private static final LinkOption NO_LINK = LinkOption.NOFOLLOW_LINKS;

    private record Drive(Path root, boolean writable) {}
    private record Location(Path path, Drive drive) {}
    private record Descriptor(FileChannel channel, boolean writable) {}

    /** State that follows a guest task, not the carrier thread. */
    public static final class Task {
        private final GuestHostIO host;
        private final DataHeap heap;
        private final Map<Character,Path> cwd = new HashMap<>();
        private char drive;
        private Task(GuestHostIO host, DataHeap heap, char drive) {
            this.host = host;
            this.heap = heap;
            this.drive = drive;
        }
    }

    /** Use immediately around a guest dispatch, with the appropriate DataHeap already active. */
    public static final class Scope implements AutoCloseable {
        private final Task previous;
        private final Task current;
        private final Thread owner = Thread.currentThread();
        private volatile boolean closed;
        private Scope(Task previous, Task current) {
            this.previous = previous;
            this.current = current;
        }
        @Override public void close() {
            if (closed) return;
            if (owner != Thread.currentThread() || ACTIVE.get() != current)
                throw new IllegalStateException("Host I/O scopes must close in order");
            if (previous == null) ACTIVE.remove();
            else ACTIVE.set(previous);
            closed = true;
        }
    }

    private final Map<Character,Drive> drives = new HashMap<>();
    private final Map<Long,Descriptor> files = new HashMap<>();
    private final List<Class<?>> modules = new ArrayList<>();
    private final InputStream terminal;
    private final OutputStream console;
    private final Clock wall;
    private final LongSupplier nanoTime;
    private final long origin;
    private long nextHandle = 3;
    private volatile boolean closed;

    public GuestHostIO(OutputStream console) {
        this(console, Clock.systemUTC(), System::nanoTime);
    }

    public GuestHostIO(OutputStream console, Clock wall, LongSupplier nanoTime) {
        this(InputStream.nullInputStream(),console,wall,nanoTime);
    }

    /** The embedding program owns both streams. No standard input is opened implicitly. */
    public GuestHostIO(InputStream terminal, OutputStream console) {
        this(terminal,console,Clock.systemUTC(),System::nanoTime);
    }

    private GuestHostIO(InputStream terminal, OutputStream console, Clock wall, LongSupplier nanoTime) {
        this.terminal = new BufferedInputStream(Objects.requireNonNull(terminal));
        this.console = Objects.requireNonNull(console);
        this.wall = Objects.requireNonNull(wall);
        this.nanoTime = Objects.requireNonNull(nanoTime);
        this.origin = nanoTime.getAsLong();
    }

    private static char letter(long value) {
        if (value >= 'a' && value <= 'z') value -= 'a' - 'A';
        if (value < 'A' || value > 'Z') throw new IllegalArgumentException("Invalid guest drive");
        return (char)value;
    }

    private void checkOpen() {
        if (closed) throw new IllegalStateException("Guest host I/O is closed");
    }

    /**
     * Mount bundled source media read-only, and a separate writable host directory
     * for the persistent guest drive.
     */
    public synchronized void mount(char name, Path root, boolean writable) throws IOException {
        checkOpen();
        char drive = letter(name);
        if (Files.isSymbolicLink(root)) throw new IllegalArgumentException("Mount root may not be a symlink");
        Path real = root.toRealPath();
        if (!Files.isDirectory(real, NO_LINK)) throw new IllegalArgumentException("Mount root must be a directory");
        if (drives.putIfAbsent(drive, new Drive(real, writable)) != null)
            throw new IllegalArgumentException("Drive already mounted");
    }

    /** Reversible drive overlay for a private guest fixture or transient session. */
    public synchronized AutoCloseable mountTemporary(char name,Path root,boolean writable) throws IOException {
        final char drive=letter(name);
        mount(drive,root,writable);
        final var mounted=drives.get(drive);
        return () -> {
            synchronized (this) {
                if (!drives.remove(drive,mounted)) throw new IllegalStateException("Temporary drive scope mismatch");
            }
        };
    }

    public synchronized void registerCode(Class<?> owner) {
        checkOpen();
        Objects.requireNonNull(owner);
        if (!modules.contains(owner)) modules.add(owner);
    }

    public synchronized Task newTask(DataHeap heap, char initialDrive) {
        checkOpen();
        char drive = letter(initialDrive);
        if (!drives.containsKey(drive)) throw new IllegalArgumentException("Drive not mounted");
        return new Task(this, Objects.requireNonNull(heap), drive);
    }

    public Scope enter(Task task) {
        synchronized (this) { checkOpen(); }
        Objects.requireNonNull(task);
        if (task.host != this || task.heap != DataHeap.currentOwner())
            throw new IllegalArgumentException("Host I/O task does not match the active guest heap");
        Task previous = ACTIVE.get();
        if (previous == task) throw new IllegalStateException("Host I/O task is already active here");
        ACTIVE.set(task);
        return new Scope(previous, task);
    }

    private static Task active() {
        Task task = ACTIVE.get();
        if (task == null || task.heap != DataHeap.currentOwner())
            throw new IllegalStateException("No matching active guest host I/O");
        task.host.checkOpen();
        return task;
    }

    private record GuestBuffer(MemorySegment segment,long frame,int capacity) {
        ByteBuffer forRead() {
            if(capacity==0) return ByteBuffer.allocate(0);
            return segment!=null ? segment.asByteBuffer() : ByteBuffer.wrap(NativeMemory.readFrame(frame,capacity));
        }
        ByteBuffer forWrite() {
            return segment!=null ? segment.asByteBuffer() : ByteBuffer.allocate(capacity);
        }
        void finishWrite(ByteBuffer bytes) {
            if(segment==null && bytes.position()!=0) NativeMemory.writeFrame(frame,bytes.array(),bytes.position());
        }
        void setLong(long value) {
            if(segment!=null) segment.set(LONG,0,value);
            else NativeMemory.writeFrame(frame,ByteBuffer.allocate(8).order(ByteOrder.nativeOrder()).putLong(value).array(),8);
        }
    }

    private static GuestBuffer buffer(Task task,long ptr,long size) {
        if(size<0 || size>FILE_LIMIT) throw new IllegalArgumentException("Guest I/O size out of range");
        if(size==0) return new GuestBuffer(null,0,0);
        var segment=task.heap.allocationTail(ptr);
        if(segment!=null && segment.byteSize()>=size)
            return new GuestBuffer(segment.asSlice(0,size),0,(int)size);
        if(segment==null && NativeMemory.frameBytesRemaining(ptr)>=size)
            return new GuestBuffer(null,ptr,(int)size);
        throw new IndexOutOfBoundsException("Guest I/O buffer outside its allocation or live frame");
    }

    private static byte[] cString(Task task, long ptr) {
        var segment = task.heap.allocationTail(ptr);
        if (segment != null) {
            long length = Math.min(segment.byteSize(), CSTRING_LIMIT);
            for (long i = 0; i < length; i++)
                if (segment.get(ValueLayout.JAVA_BYTE, i)==0)
                    return segment.asSlice(0, i).toArray(ValueLayout.JAVA_BYTE);
        } else if (NativeMemory.frameBytesRemaining(ptr)>0) {
            return NativeMemory.readFrameCString(ptr,CSTRING_LIMIT);
        } else {
            synchronized (task.host) {
                for (Class<?> owner : task.host.modules) {
                    byte[] string = ModuleBlobs.readCString(owner, ptr);
                    if (string != null && string.length <= CSTRING_LIMIT)
                        return java.util.Arrays.copyOf(string, string.length - 1);
                }
            }
        }
        throw new IllegalArgumentException("Unregistered or unterminated guest string");
    }

    private static String pathString(Task task, long ptr) {
        String path = new String(cString(task, ptr), StandardCharsets.UTF_8);
        if (path.length() > 511 || path.indexOf('\\') >= 0)
            throw new IllegalArgumentException("Invalid guest path");
        return path;
    }

    private Location resolve(Task task, String name, boolean write) {
        char driveName = task.drive;
        if (name.length() >= 2 && name.charAt(1)==':') {
            driveName = letter(name.charAt(0));
            name = name.substring(2);
        }
        if (name.indexOf(':') >= 0) throw new IllegalArgumentException("Invalid guest path");
        Drive drive = drives.get(driveName);
        if (drive == null) throw new IllegalArgumentException("Drive not mounted");
        if (write && !drive.writable) throw new IllegalArgumentException("Guest drive is read-only");
        Path relative = name.startsWith("/") ? Path.of("") : task.cwd.getOrDefault(driveName, Path.of(""));
        var parts = new ArrayList<String>();
        for (Path p : relative) if (!p.toString().isEmpty()) parts.add(p.toString());
        for (String part : name.split("/")) {
            if (part.isEmpty() || part.equals(".")) continue;
            if (part.equals("..")) {
                if (!parts.isEmpty()) parts.removeLast();
            } else {
                parts.add(part);
            }
        }
        Path full = drive.root;
        for (String part : parts) {
            full = full.resolve(part);
            if (Files.isSymbolicLink(full)) throw new IllegalArgumentException("Guest path uses a symlink");
        }
        return new Location(full, drive);
    }

    private Path local(Task task, String name, boolean write) {
        synchronized (this) { checkOpen(); return resolve(task, name, write).path; }
    }

    // KMain's virtual bootstrap also maintains the guest's CTask/CDrv view.
    // These package-only operations use the same mounted roots as VFs imports.
    synchronized Map<Character,Boolean> bootMounts() {
        checkOpen();
        var result = new java.util.TreeMap<Character,Boolean>();
        drives.forEach((name, drive) -> result.put(name, drive.writable));
        return java.util.Collections.unmodifiableMap(result);
    }

    record DrivePath(char drive, String directory) {
        String absolute() { return drive + ":" + directory; }
    }

    DrivePath bootPath(long pointer, String defaultPath, char boot, DrivePath home) {
        Task task=active();
        if (task.host!=this) throw new IllegalStateException("Boot disk requires its own I/O scope");
        String path=pointer==0 ? defaultPath : pathString(task,pointer).strip();
        char drive=task.drive;
        if (path.length()>=2 && path.charAt(1)==':') {
            drive=switch (path.charAt(0)) {
                case ':' -> boot;
                case '~' -> {
                    if(home==null) throw new IllegalArgumentException("Home not set");
                    yield home.drive;
                }
                default -> letter(path.charAt(0));
            };
            path=path.substring(2);
            if (!path.startsWith("/")) path="/"+path;
        }
        if (path.equals("~") || path.startsWith("~/")) {
            if (home==null) throw new IllegalArgumentException("Home not set");
            drive=home.drive;
            path=home.directory + path.substring(1);
        }
        synchronized (this) {
            var resolved=resolve(task,drive+":"+path,false);
            var rel=resolved.drive.root.relativize(resolved.path).toString();
            return new DrivePath(drive,"/"+rel);
        }
    }

    boolean bootChangeDirectory(DrivePath path, boolean make) {
        Task task=active();
        if (task.host!=this) throw new IllegalStateException("Boot disk requires its own I/O scope");
        synchronized (this) {
            var result=resolve(task,path.absolute(),false);
            if (!Files.isDirectory(result.path,NO_LINK)) {
                if (!make || !result.drive.writable) return false;
                try { Files.createDirectories(result.path); }
                catch (IOException failure) { return false; }
            }
            task.drive=path.drive;
            task.cwd.put(path.drive,result.drive.root.relativize(result.path));
            return true;
        }
    }

    public static long ticksMicros() {
        GuestHostIO host = active().host;
        return Math.max(0, (host.nanoTime.getAsLong() - host.origin) / 1000);
    }
    public static long ticksMillis() { return ticksMicros() / 1000; }
    public static long unixNow() { return active().host.wall.instant().getEpochSecond(); }

    public static void putS(long ptr) {
        Task task = active();
        byte[] text = cString(task,ptr);
        synchronized (task.host) {
            try { task.host.console.write(text); task.host.console.flush(); }
            catch (IOException failure) { throw new UncheckedIOException(failure); }
        }
    }

    /** The same NUL-terminated guest-heap ownership contract as native CmdLineGetStr. */
    public static long cmdLineGetStr(long prompt) {
        return readTerminalLine(prompt,false);
    }

    /** Continuous terminal input, where zero is EOF and an empty line is still a string. */
    public static long readTerminalLine(long prompt) {
        return readTerminalLine(prompt,true);
    }

    private static long readTerminalLine(long prompt, boolean distinctEof) {
        Task t=active();
        byte[] line;
        synchronized (t.host.terminal) {
            if(prompt!=0) putS(prompt);
            var buffer=new ByteArrayOutputStream();
            try {
                int ch;
                while((ch=t.host.terminal.read())>=0 && ch!='\n') {
                    if(buffer.size()==CSTRING_LIMIT-1)
                        throw new IOException("HolyC terminal line exceeds size limit");
                    if(ch==0) throw new IOException("NUL in HolyC terminal input");
                    buffer.write(ch);
                }
                if(distinctEof && ch<0 && buffer.size()==0) return 0;
            } catch(IOException failure) { throw new UncheckedIOException(failure); }
            line=buffer.toByteArray();
        }
        int count=line.length;
        if(count>0 && line[count-1]=='\r') count--;
        long result=DataHeap.calloc(count+1L,0);
        if(result==0) throw new OutOfMemoryError("HolyC terminal line");
        MemorySegment.copy(MemorySegment.ofArray(line),0,t.heap.allocation(result),0,count);
        return result;
    }

    public static void setDrive(long name) {
        Task task=active();
        synchronized (task.host) {
            char drive=letter(name);
            if(!task.host.drives.containsKey(drive)) throw new IllegalArgumentException("Drive not mounted");
            task.drive=drive;
        }
    }

    public static void setPwd(long ptr) {
        Task task=active();
        String path=ptr==0 ? "/" : pathString(task,ptr);
        synchronized (task.host) {
            char intended = task.drive;
            if(path.length()>=2 && path.charAt(1)==':') intended=letter(path.charAt(0));
            if(!path.startsWith("/") && (path.length()<2 || path.charAt(1)!=':')) path="/"+path;
            Location result=task.host.resolve(task,path,false);
            task.cwd.put(intended,result.drive.root.relativize(result.path));
        }
    }

    public static long exists(long ptr) {
        if(ptr==0) return 0;
        Task t=active();
        return Files.exists(t.host.local(t,pathString(t,ptr),false),NO_LINK)?1:0;
    }

    public static long isDir(long ptr) {
        Task t=active();
        return Files.isDirectory(t.host.local(t,pathString(t,ptr),false),NO_LINK)?1:0;
    }

    public static long fileSize(long ptr) {
        Task t=active();
        Path p=t.host.local(t,pathString(t,ptr),false);
        if(!Files.exists(p,NO_LINK)) return -1;
        try {
            if(Files.isDirectory(p,NO_LINK)) try(var list=Files.list(p)) { return list.count(); }
            return Files.size(p);
        } catch(IOException failure) { return -1; }
    }

    public static long fileUnixTime(long ptr) {
        Task t=active();
        Path p=t.host.local(t,pathString(t,ptr),false);
        try { return Files.getLastModifiedTime(p,NO_LINK).toInstant().getEpochSecond(); }
        catch(IOException failure) { return 0; }
    }

    public static long mkdir(long ptr) {
        Task t=active();
        Path p=t.host.local(t,pathString(t,ptr),true);
        if(Files.isDirectory(p,NO_LINK)) return 1;
        try { Files.createDirectory(p); return 1; }
        catch(IOException failure) { return 0; }
    }

    record SourceFile(String name,byte[] content) {}
    static SourceFile readSource(String name,String parent,int budget) throws IOException {
        var task=active();
        if(name.isEmpty() || name.length()>511 || name.indexOf('\\')>=0 || name.endsWith(".Z"))
            throw new IllegalArgumentException("Invalid or compressed HolyC source path");
        if(name.lastIndexOf('.')<=name.lastIndexOf('/')) name+=".HC";
        boolean relative=!name.startsWith("/") && (name.length()<2 || name.charAt(1)!=':');
        var candidates=new ArrayList<String>();
        if(relative && parent!=null && parent.lastIndexOf('/')>=2)
            candidates.add(parent.substring(0,parent.lastIndexOf('/')+1)+name);
        candidates.add(name);
        for(String candidate:candidates) {
            String path=candidate;
            if(path.startsWith("::/")) path="T:"+path.substring(2);
            Location result;
            synchronized(task.host) { result=task.host.resolve(task,path,false); }
            if(!Files.isRegularFile(result.path,NO_LINK)) continue;
            try(var in=Files.newInputStream(result.path,NO_LINK)) {
                if(budget<0) throw new IllegalArgumentException("HolyC include byte budget exhausted");
                byte[] source=in.readNBytes(budget+1);
                if(source.length>budget) throw new IllegalArgumentException("HolyC include byte budget exhausted");
                char drive=path.length()>1 && path.charAt(1)==':'?letter(path.charAt(0)):task.drive;
                return new SourceFile(drive+":/"+result.drive.root.relativize(result.path),source);
            }
        }
        throw new IOException("HolyC source not found: "+name);
    }

    public static long read(long ptr,long lengthAddress) {
        Task t=active();
        GuestBuffer length=lengthAddress==0?null:buffer(t,lengthAddress,8);
        if(length!=null) length.setLong(0);
        if(ptr==0) return 0;
        Path p=t.host.local(t,pathString(t,ptr),false);
        if(!Files.isRegularFile(p,NO_LINK)) return 0;
        try(var stream=Files.newInputStream(p,NO_LINK)) {
            byte[] data=stream.readNBytes((int)FILE_LIMIT+1);
            if(data.length>FILE_LIMIT) throw new IllegalArgumentException("Guest file exceeds host I/O limit");
            long result=DataHeap.calloc(data.length+1L,0);
            MemorySegment.copy(data,0,t.heap.allocation(result),ValueLayout.JAVA_BYTE,0,data.length);
            if(length!=null) length.setLong(data.length);
            return result;
        } catch(IOException failure) { return 0; }
    }

    /** Like VFsFWrite: write at offset zero without implicitly truncating the tail. */
    public static long write(long ptr,long data,long size) {
        if(ptr==0) return 0;
        Task t=active();
        Path p=t.host.local(t,pathString(t,ptr),true);
        var source=buffer(t,data,size);
        try(var file=FileChannel.open(p,StandardOpenOption.CREATE,StandardOpenOption.WRITE,NO_LINK)) {
            return size!=0 && writeAll(file,source.forRead()) ? 1 : 0;
        } catch(IOException failure) { throw new UncheckedIOException(failure); }
    }

    /** HolyC FileWrite replaces the whole virtual file rather than retaining its old tail. */
    public static long replaceFile(long ptr,long data,long size) {
        if(ptr==0) return 0;
        Task t=active();
        Path p=t.host.local(t,pathString(t,ptr),true);
        var source=buffer(t,data,size);
        try(var file=FileChannel.open(p,StandardOpenOption.CREATE,StandardOpenOption.WRITE,
                                      StandardOpenOption.TRUNCATE_EXISTING,NO_LINK)) {
            return size!=0 && writeAll(file,source.forRead()) ? 1 : 0;
        } catch(IOException failure) { throw new UncheckedIOException(failure); }
    }

    public static long list() {
        Task t=active();
        Path p=t.host.local(t,"",false);
        var entries=new ArrayList<String>();
        if(Files.isDirectory(p,NO_LINK)) try(var stream=Files.list(p)) {
            entries.add(".");
            entries.add("..");
            stream.filter(child->!Files.isSymbolicLink(child))
                .map(child->child.getFileName().toString())
                .filter(name->name.getBytes(StandardCharsets.UTF_8).length<=37)
                .sorted().forEach(entries::add);
        } catch(IOException failure) { entries.clear(); }
        long result=DataHeap.calloc((entries.size()+1L)*8L,0);
        MemorySegment table=t.heap.allocation(result);
        var allocated=new ArrayList<Long>();
        try {
            for(int i=0;i<entries.size();i++) {
                byte[] value=entries.get(i).getBytes(StandardCharsets.UTF_8);
                long address=DataHeap.calloc(value.length+1L,0);
                allocated.add(address);
                MemorySegment.copy(value,0,t.heap.allocation(address),ValueLayout.JAVA_BYTE,0,value.length);
                table.set(LONG,i*8L,address);
            }
            return result;
        } catch(RuntimeException | Error failure) {
            for(long ptr:allocated) DataHeap.free(ptr);
            DataHeap.free(result);
            throw failure;
        }
    }

    public static long open(long ptr,long writable) {
        Task t=active();
        synchronized(t.host) {
            Path p=t.host.resolve(t,pathString(t,ptr),writable!=0).path;
            if(t.host.files.size()>=HANDLE_LIMIT || Files.isDirectory(p,NO_LINK)) return -1;
            try {
                var f=writable!=0?FileChannel.open(p,StandardOpenOption.CREATE,StandardOpenOption.READ,StandardOpenOption.WRITE,NO_LINK)
                    :FileChannel.open(p,StandardOpenOption.READ,NO_LINK);
                long handle=t.host.nextHandle++;
                t.host.files.put(handle,new Descriptor(f,writable!=0));
                return handle;
            } catch(IOException failure) { return -1; }
        }
    }
    public static void closeFile(long handle) {
        var host=active().host;
        synchronized(host) {
            Descriptor f=host.files.remove(handle);
            if(f!=null) try { f.channel.close(); } catch(IOException ignored) {}
        }
    }

    public static long seek(long off,long handle) {
        var host=active().host;
        synchronized(host) {
            Descriptor f=host.files.get(handle);
            if(f==null || off < -1) return 0;
            try { f.channel.position(off==-1 ? f.channel.size() : off); return 1; }
            catch(IOException failure) { return 0; }
        }
    }
    private static long blockSize(long size,long count) {
        if(size<0 || count<0) throw new IllegalArgumentException("Invalid guest block size");
        return Math.multiplyExact(size,count);
    }
    public static long blockRead(long address,long size,long count,long handle) {
        Task t=active();
        synchronized(t.host) {
            Descriptor f=t.host.files.get(handle);
            if(f==null) return 0;
            try {
                GuestBuffer destination=buffer(t,address,blockSize(size,count));
                ByteBuffer target=destination.forWrite();
                try {
                    while(target.hasRemaining()) if(f.channel.read(target)<=0) return 0;
                    return 1;
                } finally { destination.finishWrite(target); }
            } catch(IOException failure) { return 0; }
        }
    }
    public static long blockWrite(long address,long size,long count,long handle) {
        Task t=active();
        synchronized(t.host) {
            Descriptor f=t.host.files.get(handle);
            if(f==null || !f.writable) return 0;
            try { return writeAll(f.channel,buffer(t,address,blockSize(size,count)).forRead())?1:0; }
            catch(IOException failure) { return 0; }
        }
    }
    private static boolean writeAll(FileChannel file,ByteBuffer from) throws IOException {
        while(from.hasRemaining()) if(file.write(from)<=0) return false;
        return true;
    }

    public static long truncate(long ptr,long size) {
        Task t=active();
        if(size<0 || size>FILE_LIMIT) return 0;
        Path p=t.host.local(t,pathString(t,ptr),true);
        try(var channel=FileChannel.open(p,StandardOpenOption.WRITE,NO_LINK)) {
            if(size<=channel.size()) channel.truncate(size);
            else { channel.position(size-1); if(!writeAll(channel,ByteBuffer.allocate(1))) return 0; }
            return 1;
        } catch(IOException failure) { return 0; }
    }

    public static long delete(long ptr) {
        Task t=active();
        Location location;
        synchronized(t.host) { location=t.host.resolve(t,pathString(t,ptr),true); }
        Path p=location.path;
        if(p.equals(location.drive.root) || !Files.exists(p,NO_LINK)) return 0;
        try {
            if(Files.isDirectory(p,NO_LINK)) {
                List<Path> paths;
                try(var entries=Files.walk(p)) { paths=entries.sorted(Comparator.reverseOrder()).toList(); }
                // Files.walk does not follow links: deleting one cannot delete its target.
                for(Path child:paths) Files.delete(child);
            } else Files.delete(p);
            return 1;
        } catch(IOException failure) { return 0; }
    }

    @Override public synchronized void close() {
        if(closed) return;
        closed=true;
        for(var f:files.values()) try { f.channel.close(); } catch(IOException ignored) {}
        files.clear();
        modules.clear();
    }
}
