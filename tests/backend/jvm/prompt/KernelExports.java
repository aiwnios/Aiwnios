package aiwnios.runtime;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Modifier;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import aiwnios.runtime.LiveDataMemory.Checked.Shape;

/** The native boot hash table provides types, never targets. Only explicit
 * managed capabilities and reviewed, dedicated AIR modules can supply code.
 * In particular, never reflect over the entire boot image to find a name. */
final class KernelExports {
    record Type(String name, int depth, int raw, int flags, boolean zeroDefault, Long scalarDefault) {
        static Type parse(String value, boolean arg) {
            var f = value.split(":", -1);
            if (f.length != (arg ? 6 : 3))
                throw new IllegalStateException("Malformed HCRT type " + value);
            int depth=Integer.parseInt(f[1]), raw=Integer.parseInt(f[2]);
            int flags=arg?Integer.parseInt(f[3]):0;
            Long scalar=arg && !f[5].equals("-") ? Long.parseLong(f[5]) : null;
            boolean zero=arg && f[4].equals("1");
            if(scalar!=null && (depth!=0 || raw<1 || raw==9 || raw>10 || (flags&1)==0 ||
                               (scalar==0)!=zero))
                throw new IllegalStateException("Invalid HCRT scalar default " + value);
            return new Type(f[0],depth,raw,flags,zero,scalar);
        }

        Class<?> carrier() {
            if (depth > 0) return long.class;
            return switch (raw) {
                case -1, -2 -> void.class;
                case 10 -> double.class;
                default -> long.class;
            };
        }
    }

    record Prototype(String name, long hashFlags, int flags, boolean hasCode, Type result, List<Type> args) {
        MethodType descriptor() {
            return MethodType.methodType(result.carrier(), args.stream().map(Type::carrier).toList());
        }

        Map<Integer, Long> defaults() {
            var defaults = new LinkedHashMap<Integer, Long>();
            for (int i = 0; i < args.size(); i++) {
                var arg = args.get(i);
                // Line accepts a managed call token for its plot callback.
                boolean plot = name.equals("Line") && i==7 && arg.flags()==8 && arg.depth()==1;
                if (!plot && (arg.flags() & (2 | 4 | 8 | 16)) != 0)
                    throw new IllegalStateException("HCRT export needs an explicit adapter: " + name);
                if (arg.scalarDefault()!=null) defaults.put(i,arg.scalarDefault());
                else if (arg.zeroDefault()) defaults.put(i,0L);
                else if ((arg.flags() & 1) != 0)
                    throw new IllegalStateException("HCRT export has an unsupported pointer default: " + name);
            }
            return Map.copyOf(defaults);
        }
    }

    record Target(Prototype signature, MethodHandle handle) {}

    private static final Map<String, Prototype> FUNCTIONS = load();

    private static Map<String, Prototype> load() {
        var functions = new LinkedHashMap<String, Prototype>();
        try (var in = KernelExports.class.getResourceAsStream("/hcrt-functions.tsv")) {
            if (in == null) throw new IllegalStateException("Missing HCRT function ABI");
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-HCRT-FUNCTIONS-2".equals(lines.readLine()))
                    throw new IllegalStateException("Unexpected HCRT function ABI");
                String line;
                while ((line = lines.readLine()) != null) {
                    var fields = line.split("\t", -1);
                    if (fields.length < 6 || fields.length != Integer.parseInt(fields[3]) + 6 ||
                        functions.size() >= 16384 || line.length() > 4096)
                        throw new IllegalStateException("Invalid HCRT row");
                    var args = new ArrayList<Type>();
                    for (int i = 6; i < fields.length; i++) args.add(Type.parse(fields[i], true));
                    var fn = new Prototype(fields[0], Long.parseLong(fields[1]), Integer.parseInt(fields[2]),
                        fields[4].equals("1"), Type.parse(fields[5], false), List.copyOf(args));
                    if (functions.putIfAbsent(fn.name(), fn) != null)
                        throw new IllegalStateException("Duplicate HCRT function " + fn.name());
                }
            }
        } catch (IOException e) {
            throw new IllegalStateException("Cannot read HCRT function ABI", e);
        }
        return Map.copyOf(functions);
    }

    static Prototype signature(String name) { return signature(name,false); }

    static Prototype signature(String name,boolean variadic) {
        var fn = FUNCTIONS.get(name);
        // HTF_PRIVATE, HTF_UNRESOLVED, Ff_DOT_DOT_DOT and Ff_INTERRUPT.
        if (fn == null || !fn.hasCode() || (fn.hashFlags() & 0x40800000) != 0 ||
            (fn.flags() & 0x100) != 0 || ((fn.flags() & 0x4000)!=0)!=variadic ||
            fn.args().size() > 16)
            throw new IllegalStateException("Not a callable HCRT symbol: " + name);
        return fn;
    }

    static Target target(String name, MethodHandle handle) {
        var fn = signature(name);
        if (!fn.descriptor().equals(handle.type()))
            throw new IllegalStateException("HCRT descriptor mismatch for " + name + ": " +
                                            handle.type() + ", expected " + fn.descriptor());
        if (handle.type().returnType() == void.class)
            handle = MethodHandles.filterReturnValue(handle, MethodHandles.constant(long.class, 0L));
        return new Target(fn, handle);
    }

    /** Load only entries explicitly emitted into the image manifest. Existing
     * checked host or HCRT bindings take precedence over automatic exports. */
    static List<Target> automatic(ClassLoader loader, java.util.Set<String> existing)
            throws ReflectiveOperationException {
        var list = new ArrayList<Target>();
        var seen = new java.util.HashSet<String>();
        try (var in = KernelExports.class.getResourceAsStream("/hcrt-auto.tsv")) {
            if (in == null)
                return List.of(); // compatible with pre-automatic images
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-HCRT-AUTO-1".equals(lines.readLine()))
                    throw new IllegalStateException("Unexpected automatic HCRT manifest");
                for (String line; (line = lines.readLine()) != null;) {
                    var fields = line.split("\t", -1);
                    if (line.length() > 4096 || fields.length != 4 ||
                        !fields[0].matches("[A-Za-z_][A-Za-z_0-9]*") ||
                        !FUNCTIONS.containsKey(fields[0]) || !seen.add(fields[0]))
                        throw new IllegalStateException("Malformed automatic HCRT manifest");
                    String name = fields[0];
                    if (!fields[2].equals("emitted")) {
                        if (!fields[1].equals("-") ||
                            !List.of("not-emitted", "blocked-dependency", "compiler-rejected",
                                     "host-provided", "host-required", "virtual-or-out-of-scope").contains(fields[2]))
                            throw new IllegalStateException("Invalid automatic HCRT state: " + name);
                        continue;
                    }
                    String owner = fields[1];
                    var fn = signature(name);
                    if (!owner.equals("HcrtAuto_" + name) || (!autoScalar(fn.result()) &&
                            fn.result().carrier()!=void.class) || (fn.flags()&0x7f00)!=0)
                        throw new IllegalStateException("Invalid automatic HCRT binding: " + name);
                    var plan=checkedPlan(fn,fields[3]);
                    if (existing.contains(name))
                        continue;
                    var klass = Class.forName(owner, false, loader);
                    var handle = MethodHandles.publicLookup().findStatic(klass, name, fn.descriptor());
                    if (plan!=null) {
                        var call=MethodHandles.lookup().findStatic(KernelExports.class,"checked",
                            MethodType.methodType(Object.class,MethodHandle.class,CheckedPlan.class,Object[].class));
                        handle=MethodHandles.insertArguments(call,0,handle,plan)
                            .asCollector(Object[].class,plan.widths().length).asType(fn.descriptor());
                    }
                    list.add(target(name, handle));
                }
                if (!seen.equals(FUNCTIONS.keySet()))
                    throw new IllegalStateException("Incomplete automatic HCRT manifest");
            }
        } catch (IOException e) {
            throw new IllegalStateException("Cannot read automatic HCRT manifest", e);
        }
        return List.copyOf(list);
    }

    private record CheckedPlan(long[] widths,Shape[] types) {}
    private static Object checked(MethodHandle target,CheckedPlan plan,Object[] args) throws Throwable {
        try(var scope=new LiveDataMemory.Checked.Scope(plan.widths(),args,plan.types())) {
            return target.invokeWithArguments(args);
        } catch(IndexOutOfBoundsException | IllegalStateException | IllegalArgumentException bad) {
            if(plan.types()==null) throw bad;
            throw new PromptHost.SourceFailure("Guest graph: "+bad.getMessage());
        } catch(StackOverflowError recursion) {
            if(plan.types()==null) throw recursion;
            throw new PromptHost.SourceFailure("Guest graph nesting limit");
        }
    }

    // Recompute the checked operand shape from the image ABI. The generator
    // cannot widen the authorized range by changing a policy string.
    private static CheckedPlan checkedPlan(Prototype fn,String closure) {
        long[] widths=new long[fn.args().size()];
        Shape[] types=new Shape[widths.length];
        boolean hasPointers=false,graph=false,cursor=false;
        for(int i=0;i<widths.length;i++) {
            Type arg=fn.args().get(i);
            if((arg.flags()&30)!=0) throw new IllegalStateException("Unsupported argument: "+fn.name());
            if(autoScalar(arg)) continue;
            if(arg.depth()==2 && widths.length==1 && arg.raw()>=1 && arg.raw()<=10) {
                // AIR proved a read-only word fed back to this cursor.
                var slot=new Shape(8);
                slot.fields.put(0L,slot);
                types[i]=slot;
                widths[i]=8;
                cursor=graph=hasPointers=true;
                continue;
            }
            if(arg.depth()!=1) throw new IllegalStateException("Unsupported pointer: "+fn.name());
            widths[i]=switch(arg.raw()) {
                case 1,2 -> 1;
                case 3,4 -> 2;
                case 5,6 -> 4;
                case 7,8,10 -> 8;
                case 9 -> {
                    var layout=KernelTypes.checkedLayout(arg.name());
                    if(KernelTypes.hasDataLinks(arg.name())) {types[i]=layout; graph=true;}
                    yield layout.width;
                }
                default -> throw new IllegalStateException("Unsupported layout: "+fn.name());
            };
            hasPointers=true;
        }
        fn.defaults();
        String prefix=cursor?"cursor:":graph?"graph:":"checked:";
        String policy=hasPointers?prefix+java.util.Arrays.stream(widths)
            .mapToObj(Long::toString).collect(java.util.stream.Collectors.joining(","))+";":"";
        if(!closure.startsWith(policy) || !closure.substring(policy.length()).matches(
                "(?:[A-Za-z_][A-Za-z_0-9]*,)*"+fn.name()))
            throw new IllegalStateException("Incorrect automatic policy: "+fn.name());
        return hasPointers?new CheckedPlan(widths,graph?types:null):null;
    }

    private static boolean autoScalar(Type type) {
        return type.depth() == 0 && type.raw() >= 1 && type.raw() <= 10 && type.raw() != 9;
    }

    private static long record(long size, long address) {
        if (!DataHeap.currentOwner().containsRange(address,size))
            throw new IndexOutOfBoundsException("HCRT record outside owned guest storage");
        return address;
    }

    private static long optionalRecord(long size, long address) {
        return address == 0 ? 0 : record(size, address);
    }

    private static MethodHandle storage(Prototype fn, MethodHandle handle) throws ReflectiveOperationException {
        // This is a fixed list of reviewed shapes, not a generic permission
        // to expose arbitrary startup methods by matching their names.
        long[] widths = switch (fn.name()) {
            case "SwapU8" -> new long[]{1, 1};
            case "SwapU16" -> new long[]{2, 2};
            case "SwapU32" -> new long[]{4, 4};
            case "SwapI64" -> new long[]{8, 8};
            case "DCSymmetrySet" -> new long[]{KernelTypes.recordBytes("CDC"), 0, 0, 0, 0};
            case "DCReflect" -> new long[]{KernelTypes.recordBytes("CDC"), 8, 8, 8};
            case "ClipLine" -> new long[]{8, 8, 8, 8, 0, 0, 0, 0};
            default -> throw new IllegalStateException("Unknown HCRT storage ABI: " + fn.name());
        };
        if (fn.args().size() != widths.length)
            throw new IllegalStateException("Wrong HCRT storage arity: " + fn.name());
        for (int i = 0; i < widths.length; i++) {
            var arg = fn.args().get(i);
            if (arg.depth() != (widths[i] == 0 ? 0 : 1))
                throw new IllegalStateException("Wrong HCRT storage type: " + fn.name());
            if (widths[i] == 0) continue;
            var check = MethodHandles.lookup().findStatic(KernelExports.class,
                arg.zeroDefault() ? "optionalRecord" : "record",
                MethodType.methodType(long.class, long.class, long.class));
            handle = MethodHandles.filterArguments(handle, i, MethodHandles.insertArguments(check, 0, widths[i]));
        }
        return handle;
    }

    private static void threeRecords(long bytes,long a,long b,long c) {
        if(!DataHeap.currentOwner().containsTriple(a,b,c,bytes))
            throw new IndexOutOfBoundsException("HCRT record outside owned guest storage");
    }

    private static MethodHandle vector(Prototype fn, MethodHandle handle) throws ReflectiveOperationException {
        if(fn.args().size()==3) {
            var name=fn.args().getFirst().name();
            if((name.equals("CD3") || name.equals("CD3I32")) &&
                    fn.args().stream().allMatch(a->a.depth()==1 && name.equals(a.name()))) {
                var check=MethodHandles.lookup().findStatic(KernelExports.class,"threeRecords",
                    MethodType.methodType(void.class,long.class,long.class,long.class,long.class));
                return MethodHandles.foldArguments(handle,
                    MethodHandles.insertArguments(check,0,KernelTypes.recordBytes(name)));
            }
        }
        var check = MethodHandles.lookup().findStatic(KernelExports.class, "record",
            MethodType.methodType(long.class, long.class, long.class));
        for (int i = 0; i < fn.args().size(); i++) {
            var arg = fn.args().get(i);
            if (arg.depth() == 0) continue;
            if (arg.depth() != 1 || !(arg.name().equals("CD3") || arg.name().equals("CD3I32")))
                throw new IllegalStateException("Unexpected HCRT vector ABI: " + fn.name());
            handle = MethodHandles.filterArguments(handle, i,
                MethodHandles.insertArguments(check, 0, KernelTypes.recordBytes(arg.name())));
        }
        return handle;
    }

    static List<Target> desktop(ClassLoader loader, Class<?> raster) throws Throwable {
        var targets = new TreeMap<String, Target>();
        var lookup = MethodHandles.publicLookup();
        var check = lookup.findStatic(Class.forName("aiwnios.runtime.HcrtMatrix", false, loader), "checked",
                MethodType.methodType(MethodHandle.class, String.class, MethodHandle.class));
        for (String owner : List.of("HcrtMatrixRotation", "HcrtMatrixProduct", "HcrtGameMath", "HcrtGameStorage", "HcrtVectorMath")) {
            for (var m : Class.forName(owner, false, loader).getDeclaredMethods()) {
                var name = m.getName();
                if (!Modifier.isPublic(m.getModifiers()) || !Modifier.isStatic(m.getModifiers()) ||
                        name.equals("MatrixDCBytes")) continue;
                var h = lookup.unreflect(m);
                if (owner.startsWith("HcrtMatrix"))
                    h = (MethodHandle) check.invokeExact(name, h);
                else if (owner.equals("HcrtGameStorage"))
                    h = storage(signature(name), h);
                else if (owner.equals("HcrtVectorMath"))
                    h = vector(signature(name), h);
                else {
                    var fn = signature(name);
                    if (fn.result().depth() != 0 || fn.args().stream().anyMatch(a -> a.depth() != 0))
                        throw new IllegalStateException("Non-scalar method in the HCRT math module: " + name);
                }
                if (targets.putIfAbsent(name, target(name, h)) != null)
                    throw new IllegalStateException("Duplicate HCRT export: " + name);
            }
        }
        for (String name : List.of("RandI16", "RandU32", "RandI64", "RandU64", "Rand"))
            targets.put(name, target(name, lookup.findStatic(raster, name, signature(name).descriptor())));
        return List.copyOf(targets.values());
    }

    static List<Target> raster(ClassLoader loader) throws ReflectiveOperationException {
        var lookup=MethodHandles.publicLookup();
        var guard=lookup.findStatic(Class.forName("aiwnios.runtime.HcrtRaster",false,loader),"checked",
            MethodType.methodType(MethodHandle.class,String.class,MethodHandle.class));
        var methods=Map.of(
            "HcrtRasterClip",List.of("GrClamp"),
            "HcrtRasterDCClip",List.of("DCClipLine"),
            "HcrtRasterTriangle",List.of("GrFillTri0"),
            "HcrtRasterMesh",List.of("GrFillPoly3","Gr3Mesh"),
            "HcrtRasterRectangle",List.of("GrRect3"),
            "HcrtCompiledGraphics",List.of("GrRect","DCTransform","ScanMsg"),
            "HcrtCompiledTask",List.of("Seed"),
            "HcrtGameInput",List.of("GetKey"),
            "HcrtRaster3D",List.of("Line","GrLine3","GrLineFat3","GrPlot3","GrPlot3B","GrBlot","GrBlot3",
                                 "GrFillCircle","GrFillSemiCircle","GrPlot","GrPeek","GrHLine","GrVLine"));
        var result=new TreeMap<String,Target>();
        // The entire input module has a checked ABI.
        var groups=new TreeMap<>(methods);
        groups.put("HcrtGameMessages",List.of("GetMsg","FlushMsgs"));
        groups.put("HcrtKeyScan",List.of("ScanChar"));
        for(var group:groups.entrySet()) {
            var owner=Class.forName(group.getKey(),false,loader);
            for(String name:group.getValue()) {
                var method=lookup.findStatic(owner,name,signature(name).descriptor());
                try {result.put(name,target(name,(MethodHandle)guard.invokeExact(name,method)));}
                catch(ReflectiveOperationException ex) {throw ex;}
                catch(RuntimeException | Error ex) {throw ex;}
                catch(Throwable ex) {throw new IllegalStateException("Could not validate raster binding "+name,ex);}
            }
        }
        // The build selects original public HCRT bodies. Discover their
        // descriptors here; never publish an unreviewed pointer signature.
        for(String owner:List.of("HcrtDrawing","HcrtPolar")) {
            for(var method:Class.forName(owner,false,loader).getDeclaredMethods()) {
                var name=method.getName();
                if(!Modifier.isPublic(method.getModifiers()) || !Modifier.isStatic(method.getModifiers()) ||
                        !FUNCTIONS.containsKey(name) || name.startsWith("Sprite") ||
                        (!name.startsWith("Gr") && !name.startsWith("DC") && owner.equals("HcrtDrawing")) ||
                        name.startsWith("GrRayLen") || name.equals("GrFloodFillRay")) continue;
                try {
                    var h=lookup.unreflect(method);
                    result.put(name,target(name,(MethodHandle)guard.invokeExact(name,h)));
                } catch(ReflectiveOperationException ex) {throw ex;}
                catch(RuntimeException | Error ex) {throw ex;}
                catch(Throwable ex) {throw new IllegalStateException("Could not validate drawing binding "+name,ex);}
            }
        }
        var host=Class.forName("aiwnios.runtime.HcrtRaster",false,loader);
        result.put("Arg",target("Arg",lookup.findStatic(host,"argument",signature("Arg").descriptor())));
        for(var method:Class.forName("HcrtGameModal",false,loader).getDeclaredMethods()) {
            String name=method.getName();
            if(Modifier.isStatic(method.getModifiers()) && Modifier.isPublic(method.getModifiers()) &&
                    FUNCTIONS.containsKey(name))
                result.put(name,target(name,lookup.unreflect(method)));
        }
        var graphics=Class.forName("aiwnios.runtime.HcrtGraphics",false,loader);
        for(var service:Map.of("PopUp1","popupOne","PopUp2","popupTwo","PrintI","printInteger","PrintF","printFloat").entrySet()) {
            String name=service.getKey();
            result.put(name,target(name,lookup.findStatic(graphics,service.getValue(),signature(name).descriptor())));
        }
        return List.copyOf(result.values());
    }

    static List<Target> sprites(ClassLoader loader) throws ReflectiveOperationException {
        var lookup=MethodHandles.publicLookup();
        var owner=Class.forName("HcrtSpriteRaster",false,loader);
        var guard=lookup.findStatic(Class.forName("aiwnios.runtime.HcrtSprite",false,loader),"checked",
            MethodType.methodType(MethodHandle.class,MethodHandle.class));
        var result=new ArrayList<Target>();
        for(String name:List.of("Sprite3","Sprite3B")) {
            var method=lookup.findStatic(owner,name,signature(name).descriptor());
            try {result.add(target(name,(MethodHandle)guard.invokeExact(method)));}
            catch(ReflectiveOperationException ex) {throw ex;}
            catch(RuntimeException | Error ex) {throw ex;}
            catch(Throwable ex) {throw new IllegalStateException("Could not validate sprite binding "+name,ex);}
        }
        var rotation=lookup.findStatic(Class.forName("aiwnios.runtime.HcrtSprite",false,loader),"checkedRotation",
            MethodType.methodType(MethodHandle.class,String.class,MethodHandle.class));
        for(var method:Class.forName("HcrtDrawing",false,loader).getDeclaredMethods()) {
            String name=method.getName();
            if(!name.startsWith("Sprite3") || !FUNCTIONS.containsKey(name)) continue;
            try {result.add(target(name,(MethodHandle)rotation.invokeExact(name,lookup.unreflect(method))));}
            catch(ReflectiveOperationException ex) {throw ex;}
            catch(RuntimeException | Error ex) {throw ex;}
            catch(Throwable ex) {throw new IllegalStateException("Could not validate sprite rotation "+name,ex);}
        }
        var edit=Class.forName("HcrtSpriteEdit",false,loader);
        var editGuard=lookup.findStatic(Class.forName("aiwnios.runtime.HcrtSprite",false,loader),"checkedEdit",
            MethodType.methodType(MethodHandle.class,String.class,MethodHandle.class));
        for(String name:List.of("SpriteSize","SpriteTransform","SpriteInterpolate")) {
            var method=lookup.findStatic(edit,name,signature(name).descriptor());
            try {result.add(target(name,(MethodHandle)editGuard.invokeExact(name,method)));}
            catch(ReflectiveOperationException ex) {throw ex;}
            catch(RuntimeException | Error ex) {throw ex;}
            catch(Throwable ex) {throw new IllegalStateException("Could not validate sprite edit binding "+name,ex);}
        }
        return List.copyOf(result);
    }

    private static long wordTruth(long value) { return value==0?0:1; }

    static List<Target> scalars() throws ReflectiveOperationException {
        var result = new ArrayList<Target>();
        var lookup = MethodHandles.publicLookup();
        for (String name : List.of("Sin", "Cos", "Tan", "ASin", "ACos", "ATan", "Exp", "Log10",
                                   "Ln", "Floor", "Ceil", "MinI64", "MaxI64")) {
            String method = switch (name) {
                case "Ln" -> "log";
                case "MinI64" -> "min";
                case "MaxI64" -> "max";
                default -> name.toLowerCase(Locale.ROOT);
            };
            result.add(target(name, lookup.findStatic(Math.class, method, signature(name).descriptor())));
        }
        result.add(target("BCnt", lookup.findStatic(Long.class, "bitCount",
            MethodType.methodType(int.class, long.class)).asType(signature("BCnt").descriptor())));
        result.add(target("ToBool", MethodHandles.lookup().findStatic(KernelExports.class,
            "wordTruth", signature("ToBool").descriptor())));
        for (String name : List.of("ToF64", "ToI64")) {
            var type = signature(name).descriptor();
            result.add(target(name, MethodHandles.explicitCastArguments(MethodHandles.identity(type.returnType()), type)));
        }
        return List.copyOf(result);
    }
}
