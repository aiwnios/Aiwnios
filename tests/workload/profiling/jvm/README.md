# JVM gameplay recording

From the repository root, record one workload with an existing desktop JAR:

```sh
AIWN_JVM_JAR=/path/to/AiwniosGraphics.jar \
JAVA_TOOL_OPTIONS="-XX:FlightRecorderOptions=stackdepth=32 -XX:StartFlightRecording=settings=$PWD/tests/workload/profiling/jvm/lean.jfc,filename=/tmp/aiwnios-talons.jfr,dumponexit=true" \
scripts/test-jvm.sh talons
```

`lean.jfc` keeps Java execution and allocation samples, monitor waits of
100 µs or more, GC, longer compilations and deoptimizations. It omits the
second CPU sampler and park events. Inspect with `jfr summary` or export
only the events of interest with `jfr print --events`. Match the preset,
stack depth and workload on both sides of any comparison. Allocation
samples estimate traffic; post-GC heap does not measure process RSS.
