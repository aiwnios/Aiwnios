// Tinkwanios Adam/TaskRep.HC at bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1.
// The Tinkerer; license in ../LICENSE.

CTask *FindTaskRep(CTask *task,U8 *title,Bool inc_self=FALSE)
{//Depth-first search of one core's task tree. See $LK,"FindTaskByTitle",A="MN:FindTaskByTitle"$.
  CTask *task1,*res;
  CTask *sentinel=(&task->next_child_task)(U8 *)
	-offset(CTask.next_sibling_task);
  task1=task->next_child_task;
  while (task1!=sentinel) {
    if (!StrCmp(task1->task_title,title) && (inc_self || task1!=Fs))
      return task1;
    res=FindTaskRep(task1,title,inc_self);
    if (res)
      return res;
    task1=task1->next_sibling_task;
  }
  return NULL;
}

public CTask *FindTaskCore(I64 core,U8 *title,Bool inc_self=FALSE)
{//Find a task by title on one core.
  CCPU *c;
  CTask *res;
  if (core>=mp_cnt) {
    "Core %d does not exist!\n",core;
    return NULL;
  }
  c=&cpu_structs[core];
  res=FindTaskRep(c->seth_task,title,inc_self);
  return res;
}

public CTask *FindTaskByTitle(U8 *title,Bool inc_self=FALSE)
{//Find a task by its $LK,"task_title",A="MN:CTask"$ across all cores.
  I64 i;
  CTask *res;
  for (i=0;i<mp_cnt;i++) {
    res=FindTaskCore(i,title,inc_self);
    if (res)
      return res;
  }
  return NULL;
}
