// Regression test for aiwnios/Aiwnios#27 (host filesystem drive mounting):
// Verifies VFsDriveMounted, -U/--host-drive (U:), and -m L=DIR arbitrary drive mounts.

U0 TestHostDrives() {
  I64 drive;
  U8 *txt;
  I64 sz = 0;

  for (drive = 'A'; drive <= 'Z'; drive++) {
    if ((Let2Drv(drive, FALSE) != NULL) != (VFsDriveMounted(drive) != 0)) {
      Print("FAIL: drive %c Let2Drv != VFsDriveMounted\n", drive);
      ExitAiwnios(1);
    }
  }
  if (!VFsDriveMounted('T') || !VFsDriveMounted('t') ||
      VFsDriveMounted(0) || VFsDriveMounted('?')) {
    Print("FAIL: VFsDriveMounted edge cases\n");
    ExitAiwnios(1);
  }

  if (VFsDriveMounted('U')) {
    txt = FileRead("U:/hello_u.txt", &sz);
    if (!txt || sz != 11 || StrNCmp(txt, "from_u_host", 11)) {
      Print("FAIL: U: read mismatch\n");
      ExitAiwnios(1);
    }
    Free(txt);
    if (!FileWrite("U:/out_u.txt", "written_u", 9)) {
      Print("FAIL: U: write\n");
      ExitAiwnios(1);
    }
  }

  if (VFsDriveMounted('M')) {
    txt = FileRead("M:/hello_m.txt", &sz);
    if (!txt || sz != 11 || StrNCmp(txt, "from_m_host", 11)) {
      Print("FAIL: M: read mismatch\n");
      ExitAiwnios(1);
    }
    Free(txt);
    if (!FileWrite("M:/out_m.txt", "written_m", 9)) {
      Print("FAIL: M: write\n");
      ExitAiwnios(1);
    }
  }

  Print("HOST_DRIVES_ALL_PASS\n");
}

TestHostDrives;
