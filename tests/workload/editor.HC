CTask *workload_editor;
U0 WorkloadEditorInput(I64)
{
  while (!FileFind("EditorInput")) Sleep(20);
  PostMsg(workload_editor,MSG_KEY_DOWN,'Z',0,1<<JOBf_DONT_FILTER);
  PostMsg(workload_editor,MSG_KEY_DOWN,CH_CTRLS,SCF_CTRL,1<<JOBf_DONT_FILTER);
  while (!FileFind("EditorDone")) Sleep(20);
  PostMsg(workload_editor,MSG_KEY_DOWN,CH_ESC,0,1<<JOBf_DONT_FILTER);
}
UserStartUp;
WinMax;
PaletteSetStd;
workload_editor=Fs;
Spawn(&WorkloadEditorInput,NULL,"Editor test input",,Fs);
Ed("Editor.DD",DOF_WIN_MAX);
FileWrite("EditorReturned","yes",3);
ExitAiwnios(0);
