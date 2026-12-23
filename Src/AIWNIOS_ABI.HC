#ifndef AIWNIOS_ABI_HC
#define AIWNIOS_ABI_HC

//
// Target ABI selection for #exe{} blocks.
//
// The runtime keeps a thread-local TARGET ABI stack, separate from the
// driver's active profile. A profile pushed here is inherited by AOT units
// compiled after the #exe{} block, until it is popped or reset; it does not
// change the ABI of the #exe{} statements themselves. Specifications use the
// same grammar as -mabi= ("preset[,key=value...]"), for example
// "templeos-peephole" or "aiwnios-sysv,tls=host".
//

extern I64 AirAbiSet(U8 *spec);
extern I64 AirAbiPush(U8 *spec);
extern I64 AirAbiPop();
extern U8 *AirAbiCurrent();
extern I64 AirAbiReset();

// Reject a target ABI change while a function body is being compiled: its
// frame and argument layout are already fixed by the time an inner #exe{}
// runs. #exe{} itself runs with a fresh hash-table context whose `fun` is
// cleared, so walk the saved outer contexts for the enclosing function.
public U0 AirAbiRequireTopLevel()
{
  CCmpCtrl *cc=Fs->last_cc;
  CLexHashTableContext *h;
  if (!cc || cc==&Fs->next_cc)
    return;
  for (h=cc->htc.next;h&&!h->fun;h=h->next);
  if (h&&h->fun)
    LexExcept(cc,"AirAbi: changing the target ABI inside a function body is not supported at ");
}

// Replace the target ABI for the following AOT units.
public U0 AirAbi(U8 *spec)
{
  CCmpCtrl *cc=Fs->last_cc;
  AirAbiRequireTopLevel();
  if (AirAbiSet(spec)<0) {
    if (cc && cc!=&Fs->next_cc)
      LexExcept(cc,"AirAbi: invalid ABI profile at ");
    throw('Compiler');
  }
}

// Drop every target ABI selection and return to the driver's profile.
public U0 AirAbiEnd()
{
  AirAbiRequireTopLevel();
  AirAbiReset();
}

#endif
