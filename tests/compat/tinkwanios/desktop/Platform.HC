// The hosted allocator has no TempleOS debug heap-fill mode. Tinkwanios
// also leaves sys_heap_init_flag false in Kernel/KGlbls.HC (bbdf1b8c).
// This is an immutable capability, not a way to silently enable or skip tests.
#ifndef sys_heap_init_flag
#define sys_heap_init_flag FALSE
#endif
