__attribute__((constructor)) static void init(void) {
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll) {
    pNtCreateTimer2 =
        (PFN_NtCreateTimer2)(void *)GetProcAddress(ntdll, "NtCreateTimer2");
    pNtSetTimer2 =
        (PFN_NtSetTimer2)(void *)GetProcAddress(ntdll, "NtSetTimer2");
    pNtCancelTimer2 =
        (PFN_NtCancelTimer2)(void *)GetProcAddress(ntdll, "NtCancelTimer2");
    pNtWaitForSingleObject = (PFN_NtWaitForSingleObject)(void *)GetProcAddress(
        ntdll, "NtWaitForSingleObject");
  }
}
