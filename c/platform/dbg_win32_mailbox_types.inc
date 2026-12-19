typedef struct _CDbgMsgQue {
  CQue base;
  char msg[0x100];
} _CDbgMsgQue;

static CQue debugger_msgs;
static HANDLE debugger_mtx;
static HANDLE debugger_msg_ev;
