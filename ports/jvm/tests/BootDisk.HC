I64 BootDisk() {
  BlkDevsInitAll;
  DskChg(':');
  HomeSet("/");
  return Cd("/");
}

I64 BootDiskWalk() {
  HomeSet("T:/home");
  if (!Cd(NULL)) return -1;
  if (!VFsExists("payload.txt")) return -2;
  if (!Cd("../created",TRUE)) return -3;
  if (Cd("H:/missing",TRUE)) return -4;
  if (Cd("T:/escape")) return -5;
  DskChg('H');
  if (!VFsExists("readme")) return -6;
  if (!Cd("::/")) return -7;
  return 7;
}
