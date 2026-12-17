# A shared HolyC counter in one JVM class

Use the same native Aiwnios binary and matching boot directory as in
[the single-function demo](../README.md). With absolute paths in `AIWN`
and `BOOT`, run from the Aiwnios checkout:

```sh
out=$(mktemp -d)
python3 ports/jvm/tools/holyc-to-jvm.py --module --globals Counter "$AIWN" "$BOOT" \
  ports/jvm/examples/module/Counter.HC Read,TwiceThrough,Add "$out/Slop.class"
javac -cp "$out" -d "$out" ports/jvm/examples/module/Main.java
java -Xverify:all -cp "$out" Main
# 42
```

Java calls `TwiceThrough` once. The two calls to `Add` are ordinary JVM
`invokestatic` instructions and both update the same class-local `Counter`
field. There is no native callee, Unsafe helper, Aiwnios process, or generated
Java source needed to run the output. The host Aiwnios is the compiler only.
