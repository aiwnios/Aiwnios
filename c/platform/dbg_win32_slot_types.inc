#define HARD_CORE_CNT 64
static HANDLE active_threads[HARD_CORE_CNT];
static DWORD active_tids[HARD_CORE_CNT];
static HANDLE thread_resume_ev[HARD_CORE_CNT];
