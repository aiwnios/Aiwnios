I64 sound_parent_done,sound_child_started;

U0 ProbeSoundParentEnd()
{
  sound_parent_done++;
}

U0 ProbeSoundParent(I64 unused)
{
  Fs->task_end_cb=&ProbeSoundParentEnd;
  CTask *child=Noise(3000,86,110);
  if (!child)
    return;
  I64 deadline=__GetTicks+1500;
  while (!child->task_end_cb && __GetTicks<deadline)
    Sleep(1);
  sound_child_started=child->task_end_cb!=NULL;
}

I64 ProbeSound()
{
  I64 before=music.mute,seen=0,deadline=__GetTicks+3000;
  CTask *task=Noise(250,86,110);
  if (!task || music.mute!=before+1)
    return -1;
  while (music.mute!=before && __GetTicks<deadline) {
    if (task->task_end_cb)
      seen=1;
    Sleep(1);
  }
  if (!seen || music.mute!=before)
    return -2;

  task=Sweep(3000,86,110);
  if (!task || music.mute!=before+1)
    return -3;
  deadline=__GetTicks+1500;
  while (!task->task_end_cb && __GetTicks<deadline)
    Sleep(1);
  if (!task->task_end_cb || !Kill(task) || music.mute!=before)
    return -4;

  sound_child_started=0;
  sound_parent_done=0;
  task=Spawn(&ProbeSoundParent,0,"SoundTest",,Fs);
  deadline=__GetTicks+2000;
  while (!sound_parent_done && __GetTicks<deadline)
    Sleep(1);
  if (!task || !sound_child_started || sound_parent_done!=1 || music.mute!=before+1)
    return -5;
  if (!Kill(task) || sound_parent_done!=1 || music.mute!=before)
    return -6;
  return 143;
}
