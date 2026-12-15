# HolyC called from Java

These examples use the actual self-hosted HolyC compiler to lower to AIR and
emit a JVM class. Java does not load or run Aiwnios when calling the result.

Run from the Aiwnios checkout. Set `AIWN` to an absolute path to the native
AIR-capable Aiwnios binary and `BOOT` to the corresponding boot directory
(containing `Src`, `Doc`, `God`, `HCRT2.BIN`, and `HCRT2.DBG.Z`).
Use fresh output names:

```sh
out=$(mktemp -d)
python3 tools/holyc-to-jvm.py "$AIWN" "$BOOT" examples/holyc-jvm/Sum.HC Sum "$out/Slop.class"
javac -cp "$out" -d "$out" examples/holyc-jvm/Main.java
java -Xverify:all -cp "$out" Main
# 55
```

For native memory access, explicitly opt in and link the Java runtime helper:

```sh
python3 tools/holyc-to-jvm.py --unsafe "$AIWN" "$BOOT" examples/holyc-jvm/Bump.HC Bump "$out/SlopMemory.class"
javac -cp "$out" -d "$out" vendor/air/runtime/java/air/runtime/NativeMemory.java examples/holyc-jvm/NativeMain.java
java -Xverify:all -cp "$out" NativeMain
# 42
```

`NativeMain.java` allocates its own eight bytes of off-heap memory, passes the
address as a Java `long`, and frees it in `finally`. The caller must keep the
address valid for the duration of each call. The unsafe runtime cannot prove
that a raw address is live or in bounds. Exporting a function does not boot
the complete Aiwnios runtime on the JVM.
