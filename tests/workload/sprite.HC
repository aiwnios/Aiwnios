U0 WorkloadSpriteInput(CTask *game)
{
  while (!FileFind("SpriteDown")) Sleep(20);
  PostMsg(game,MSG_KEY_DOWN,0,SC_CURSOR_DOWN,1<<JOBf_DONT_FILTER);
  while (!FileFind("SpriteDone")) Sleep(20);
  PostMsg(game,MSG_KEY_DOWN,CH_ESC,0,1<<JOBf_DONT_FILTER);
}
UserStartUp;
WinMax;
PaletteSetStd;
Spawn(&WorkloadSpriteInput,Fs,"Sprite test input",,Fs);
#include "Demo/Games/ElephantWalk.HC"
FileWrite("SpriteReturned","yes",3);
ExitAiwnios(0);
