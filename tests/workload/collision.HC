U0 WorkloadCollisionInput(CTask *game)
{
  while (!FileFind("CollisionDone")) Sleep(20);
  PostMsg(game,MSG_KEY_DOWN,CH_ESC,0,1<<JOBf_DONT_FILTER);
}
UserStartUp;
WinMax;
PaletteSetStd;
Seed(12345);
Spawn(&WorkloadCollisionInput,Fs,"Collision test input",,Fs);
#include "Demo/Games/Collision.HC"
FileWrite("CollisionReturned","yes",3);
ExitAiwnios(0);
