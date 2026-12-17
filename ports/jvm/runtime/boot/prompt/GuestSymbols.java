package aiwnios.runtime;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.lang.foreign.MemorySegment;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import static aiwnios.runtime.LiveDataMemory.Checked;

/** A single prompt image. Layouts are compiler data; addresses belong only
 * to the live session. Each new parser context imports these exact cells. */
final class GuestSymbols {
    record Data(String name, String type, int stars, int raw, long width, List<Long> shape, long count,
            long address, boolean owned) {}

    final Map<String, Data> data = new LinkedHashMap<>();
    private final Map<String, List<String>> uses = new LinkedHashMap<>();
    private final Map<String, Checked.Global> cells = new LinkedHashMap<>();

    private static String identifier(String name) {
        if (!name.matches("[A-Za-z_][A-Za-z_0-9]{0,239}"))
            throw new IllegalStateException("Invalid guest symbol name");
        return name;
    }

    private static long width(String type, int stars, int raw) {
        if (stars < 0 || stars > 4)
            throw new IllegalStateException("Invalid global pointer depth");
        if (stars > 0)
            return 8;
        return switch (raw) {
            case 1, 2 -> 1;
            case 3, 4 -> 2;
            case 5, 6 -> 4;
            case 7, 8, 10 -> 8;
            case 9 -> KernelTypes.recordBytes(type);
            default -> throw new IllegalStateException("Invalid global representation: " + type);
        };
    }

    /** Host storage is canonical when present. Never manufacture an
     * all-zero stand-in for an unresolved external or complex initializer. */
    GuestSymbols(DataHeap heap, long durableHeap, Map<String, Long> host) {
        try (var in = GuestSymbols.class.getResourceAsStream("/hcrt-symbols.tsv")) {
            if (in == null)
                throw new IllegalStateException("Missing HCRT symbols");
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-HCRT-SYMBOLS-1".equals(lines.readLine()))
                    throw new IllegalStateException("Unsupported HCRT symbols");
                String line;
                while ((line = lines.readLine()) != null && !line.equals("end")) {
                    var fields = line.split("\t", -1);
                    if (fields[0].equals("literal")) {
                        // Never insert private constants in the prompt's data namespace.
                        if (fields.length != 4 || !fields[1].matches("\\$(?:0|[1-9][0-9]{0,9})")
                                || cells.containsKey(fields[1]))
                            throw new IllegalStateException("Invalid HCRT literal");
                        int size = Integer.parseInt(fields[2]);
                        if (size < 1 || size > (1 << 20) || fields[3].length() != size * 2)
                            throw new IllegalStateException("Invalid HCRT literal length");
                        long base = heap.publishLiteral(java.util.HexFormat.of().parseHex(fields[3]));
                        cells.put(fields[1], new Checked.Global(base, size));
                        continue;
                    }
                    if (line.length() > 65536 || fields.length < 3)
                        throw new IllegalStateException("Malformed HCRT symbol");
                    String name = identifier(fields[1]);
                    if (fields[0].equals("use")) {
                        var refs = List.copyOf(java.util.Arrays.asList(fields).subList(2, fields.length));
                        if (uses.putIfAbsent(name, refs) != null
                                || refs.stream().anyMatch(
                                        key -> !data.containsKey(key) && !cells.containsKey(key))
                                || refs.stream().distinct().count() != refs.size())
                            throw new IllegalStateException("Invalid HCRT data reference: " + name);
                        continue;
                    }
                    if (!fields[0].equals("data") || fields.length < 8 || fields.length > 16
                            || data.containsKey(name))
                        throw new IllegalStateException("Invalid HCRT global: " + name);
                    String type = identifier(fields[2]), kind = fields[6];
                    int stars = Integer.parseInt(fields[3]), raw = Integer.parseInt(fields[4]);
                    long width = width(type, stars, raw), count = 1;
                    boolean composite = kind.equals("bytes");
                    long bits = composite ? 0 : Long.parseUnsignedLong(fields[7]);
                    var shape = new ArrayList<Long>();
                    for (int i = 8; i < fields.length; i++) {
                        long n = Long.parseLong(fields[i]);
                        if (n < 1 || n > 65536)
                            throw new IllegalStateException("Invalid dimension: " + name);
                        count = Math.multiplyExact(count, n);
                        shape.add(n);
                    }
                    long bytes = Math.multiplyExact(count, width);
                    if (width != Long.parseLong(fields[5]) || bytes < 1 || bytes > 64L << 20
                            || !(kind.equals("external") || kind.equals("bits") || kind.equals("zero")
                                    || composite)
                            || (composite && (stars != 0 || fields[7].length() != bytes * 2))
                            || (kind.equals("bits") ? stars != 0 || raw == 9 || !shape.isEmpty()
                                                    || width < 8 && (bits >>> (8 * width)) != 0
                                                    : bits != 0))
                        throw new IllegalStateException("Invalid HCRT storage ABI: " + name);
                    long address = heap.bootSymbol(name, bytes);
                    boolean owned = false;
                    if (host.containsKey(name)) {
                        if (address != 0)
                            throw new IllegalStateException("Duplicate live storage for " + name);
                        address = host.get(name);
                        if (address == 0)
                            throw new IllegalStateException("Null storage for " + name);
                    } else if (address == 0 && !kind.equals("external")) {
                        owned = true;
                        address = DataHeap.calloc(bytes, durableHeap);
                        if (address == 0)
                            throw new OutOfMemoryError("HCRT data: " + name);
                        if (composite) {
                            var src = MemorySegment.ofArray(java.util.HexFormat.of().parseHex(fields[7]));
                            MemorySegment.copy(src, 0, heap.allocation(address), 0, bytes);
                        } else if (bits != 0)
                            heap.store(address, bits, (int) width);
                    }
                    data.put(name,
                            new Data(name, type, stars, raw, width, List.copyOf(shape), count, address,
                                    owned));
                    if (address != 0)
                        cells.put(name, new Checked.Global(address, bytes));
                }
                if (line == null || lines.readLine() != null || !data.keySet().containsAll(host.keySet()))
                    throw new IllegalStateException("Incomplete HCRT symbols");
            }
        } catch (IOException e) {
            throw new IllegalStateException("Cannot read HCRT symbols", e);
        }
    }

    /** Null denotes an unresolved external. Its caller stays unbound rather
     * than gaining permission to use a forged pointer or a shadow copy. */
    Map<String, Checked.Global> imports(String root) {
        var refs = uses.get(root);
        if (refs == null)
            return Map.of();
        var out = new LinkedHashMap<String, Checked.Global>();
        for (var name : refs) {
            var cell = cells.get(name);
            if (cell == null)
                return null;
            out.put(name, cell);
        }
        return Map.copyOf(out);
    }
}
