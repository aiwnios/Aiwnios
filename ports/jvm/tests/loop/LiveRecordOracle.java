package aiwnios.runtime;

import java.nio.file.Files;
import java.nio.file.Path;

/** Packed source-defined fields use HolyC layout (size 9, including an
 * unaligned word), not a layout reconstructed from source in Java. */
public final class LiveRecordOracle {
    public static void main(String[] args) throws Throwable {
        var module = LoopHost.compile(Files.readAllBytes(Path.of(args[0])));
        try (var heap = new DataHeap(256L * 1024); var scope = heap.enter(heap.registerHeap())) {
            long rows = DataHeap.calloc(27, 0);
            long union = DataHeap.calloc(8, 0);
            LiveDataMemory.store(union, 0x0102030405060708L, 8);
            for (int i = 0; i < 3; i++) {
                long first = module.invoke("UpdateHeader", rows + 9L * i, 270 + i, 400 - i);
                long update = module.invoke("HeaderAt", rows, i, 17 * i);
                long overlaid = module.invoke("UpdateLow", union, 64 + i);
                long reread = LiveDataMemory.load(rows + 9L * i + 1, 8);
                System.out.printf("record %d %d %d %d %d%n", i, first, update, overlaid, reread);
            }
            long packet = DataHeap.calloc(27, 0);
            LiveDataMemory.store(packet, 3, 1);
            for (int i = 0; i < 3; i++) {
                long n = module.invoke("UpdatePacket", packet, i, 260 + 7 * i);
                System.out.printf("field-array %d %d %d %d%n", i, n,
                        LiveDataMemory.load(packet + 1 + 8L * i, 8), LiveDataMemory.load(packet + 26, 1));
            }
            var local = LoopHost.compile(("class A{U8 tag;I64 value;};"
                    + "I64 F(I64 n){A a,b[2];a.tag=7;a.value=n;b[1].value=3;"
                    + "return a.tag*100+a.value+b[1].value;}")
                            .getBytes());
            if (local.invoke("F", 14) != 717)
                throw new AssertionError("Wrong packed frame layout");
            // No silent lowering of an unknown field, including in otherwise valid code.
            rejects("class A {I64 n;}; I64 F(A *p){return p->missing;}");
            rejects("class A {I64 a[0];}; I64 F(A *p){return 1;}");
            // The multidimensional parser supports these two formerly
            // rejected shapes. Check actual row strides and the last element.
            var large =
                    LoopHost.compile("class A {I64 a[9000];}; I64 F(A *p){return p->a[8999];}".getBytes());
            long data = DataHeap.calloc(9000 * 8, 0);
            LiveDataMemory.store(data + 8999 * 8, 93, 8);
            if (large.invoke("F", data) != 93)
                throw new AssertionError("Wrong large field extent");
            var grid = LoopHost.compile("class A {I64 a[2][2];}; I64 F(A *p){return p->a[1][0];}".getBytes());
            LiveDataMemory.store(data + 16, -37, 8);
            if (grid.invoke("F", data) != -37)
                throw new AssertionError("Wrong multidimensional field stride");
            rejects("class A {I64 a[65537];}; I64 F(A *p){return 1;}");
            rejects("class A {I64 a[65536][257];}; I64 F(A *p){return 1;}");
            rejects("class A {I64 a[1][1][1][1][1][1][1][1][1];}; I64 F(A *p){return 1;}");
        }
    }

    private static void rejects(String source) throws Throwable {
        try {
            LoopHost.compile(source.getBytes());
        } catch (IllegalArgumentException expected) {
            return;
        }
        throw new AssertionError("Invalid HolyC declaration accepted: " + source);
    }
}
