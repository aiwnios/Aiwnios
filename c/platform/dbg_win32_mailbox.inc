static void WriteMsg(char const *fmt, ...) {
  WaitForSingleObject(debugger_mtx, INFINITE);
  va_list l;
  va_start(l, fmt);
  _CDbgMsgQue *msg = (_CDbgMsgQue *)malloc(sizeof(_CDbgMsgQue));
  if (msg) {
    vsnprintf(msg->msg, sizeof(msg->msg), fmt, l);
    QueIns(&msg->base, debugger_msgs.last);
    SetEvent(debugger_msg_ev);
  }
  va_end(l);
  ReleaseMutex(debugger_mtx);
}

static int64_t MsgPoll(void) {
  WaitForSingleObject(debugger_mtx, INFINITE);
  int64_t r = QueCnt(&debugger_msgs) != 0;
  ReleaseMutex(debugger_mtx);
  return r;
}

/* Pop FIFO from the queue head (debugger_msgs.next), never LIFO (.last). */
static void ReadMsg(char *buf, size_t cap) {
  for (;;) {
    WaitForSingleObject(debugger_mtx, INFINITE);
    if (debugger_msgs.next != &debugger_msgs) {
      _CDbgMsgQue *msg = (_CDbgMsgQue *)debugger_msgs.next;
      snprintf(buf, cap, "%s", msg->msg);
      QueRem(&msg->base);
      free(msg);
      ReleaseMutex(debugger_mtx);
      return;
    }
    ReleaseMutex(debugger_mtx);
    WaitForSingleObject(debugger_msg_ev, 5);
  }
}
