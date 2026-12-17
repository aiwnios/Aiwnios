I64 HeapAllocCall(I64 (*fn)(I64 size,I64 heap),I64 size,I64 heap) {
  return (*fn)(size,heap);
}
I64 HeapUnaryCall(I64 (*fn)(I64 ptr),I64 ptr) {
  return (*fn)(ptr);
}
U64 HeapMetadata(CMemUnused *p,U64 caller1,U64 caller2) {
  p[-1].caller1=caller1(U8 *);
  p[-1].caller2=caller2(U8 *);
  return p[-1].hc(U64);
}
U64 HeapTaskLink(CTask *task,CHeapCtrl *heap) {
  task->data_heap=heap;
  return task->data_heap(U64);
}
U64 HeapTaskField() {
  return offset(CTask.data_heap);
}
