I64 TaskBytes() {return sizeof(CTask);}
I64 TaskInspect(CTask *t) {
  I64 n=0;
  n+=t->addr==t;
  n+=t->next_task==t;
  n+=t->last_task==t;
  n+=t->next_input_filter_task==t;
  n+=t->last_input_filter_task==t;
  n+=t->next_child_task==(t(U8 *)+offset(CTask.next_child_task)-offset(CTask.next_sibling_task));
  n+=t->last_child_task==t->next_child_task;
  n+=t->win_inhibit==WIG_TASK_DFT;
  n+=t->srv_ctrl.next_done==&t->srv_ctrl.next_done;
  n+=t->srv_ctrl.last_done==&t->srv_ctrl.next_done;
  n+=t->srv_ctrl.next_waiting==&t->srv_ctrl.next_waiting;
  n+=t->srv_ctrl.last_waiting==&t->srv_ctrl.next_waiting;
  n+=t->srv_ctrl.flags==0;
  n+=t->next_cc==&t->next_cc;
  n+=t->last_cc==&t->next_cc;
  n+=t->next_except==&t->next_except;
  n+=t->last_except==&t->next_except;
  n+=t->next_ctrl==&t->next_ctrl;
  n+=t->last_ctrl==&t->next_ctrl;
  n+=t->next_ode==&t->next_ode;
  n+=t->last_ode==&t->next_ode;
  n+=t->hash_table->mask==TASK_HASH_TABLE_SIZE-1;
  I64 i; for (i=0;i<TASK_HASH_TABLE_SIZE;i++) n+=t->hash_table->body[i]==NULL;
  return n;
}
I64 DataHandle(CTask *t) {return t->data_heap;}
I64 CodeHandle(CTask *t) {return t->code_heap;}
I64 ExpectedCount() {return TASK_HASH_TABLE_SIZE+22;}
