U0 WasmProfileCold()
{
  // Compile fresh function names inside this timed region. The named payload
  // has declarations only. File read, parsing, emission, and host linking all
  // count; this is cold guest load time, not an isolated compiler timer.
  F64 start=tS;
  I64 rc=ExeFile("/WasmProfilerPayload.HC",CCF_JUST_LOAD);
  F64 elapsed=tS-start;
  U8 *line=MStrPrint("BENCH_MARK cold_guest_load_seconds %9.6f\n",elapsed);
  if (rc) FileWrite("/WasmProfilerCold",line,StrLen(line));
  Free(line);
}
