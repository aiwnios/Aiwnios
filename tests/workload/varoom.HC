U0 WorkloadVaroomInput(CTask *game)
{
  while (!FileFind("VaroomDone")) Sleep(20);
  PostMsg(game,MSG_KEY_DOWN,CH_ESC,0,1<<JOBf_DONT_FILTER);
}
UserStartUp;
WinMax;
PaletteSetStd;
Seed(12345);
Spawn(&WorkloadVaroomInput,Fs,"Varoom test input",,Fs);
#include "Demo/Games/Varoom.HC"
FileWrite("VaroomReturned","yes",3);
ExitAiwnios(0);
