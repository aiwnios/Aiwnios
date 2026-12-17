CMenu *main_menu=MenuFile("::/Doc/EdPullDown.DD");
CMenuEntry *site=main_menu->sub,*command;
I64 parent=0;
"guest-menu-state %d %d\n",main_menu->flags,main_menu->attr;
while (site) {
  if (!site->dir) ExitAiwnios(1);
  "guest-menu -1 %d %d %d %d %s\n",site->msg_code,site->arg1,site->arg2,site->dir,site->name;
  command=site->sub;
  while (command) {
    if (command->dir || command->sub) ExitAiwnios(1);
    "guest-menu %d %d %d %d %d %s\n",parent,command->msg_code,command->arg1,command->arg2,command->dir,command->name;
    command=command->next;
  }
  parent++;
  site=site->next;
}
"guest-menu-end %d\n",parent;
ExitAiwnios(0);
