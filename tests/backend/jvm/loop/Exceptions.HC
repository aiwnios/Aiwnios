I64 MayFail(I64 x) {
  if (x<0) throw('bad');
  return x*3+9;
}
I64 Nested(I64 x) {
  I64 n=1;
  try {
    try {
      n=MayFail(x);
    } catch {
      n=31;
      if (x==-1) PutExcept;
    }
  } catch {
    PutExcept;
    n=67;
  }
  return n;
}
I64 Early(I64 x) {
  try {
    if (x>0) return 7;
    x=MayFail(x);
  } catch {
    PutExcept;
    x=42;
  }
  return x;
}
I64 Relay(I64 x) {
  try {
    x=MayFail(x);
  } catch {
    PutExcept(0); // EndCatch must propagate even after PutExcept was called.
  }
  return x;
}
I64 CatchRelay(I64 x) {
  try {
    x=Relay(x);
  } catch {
    throw('other',1);
  }
  return x;
}
I64 CatchOther(I64 x) {
  try {
    x=CatchRelay(x);
  } catch {
    PutExcept;
    x=45;
  }
  return x;
}
I64 HostTrap(I64 x) {
  try {
    x=10/x;
  } catch {
    PutExcept;
    x=73;
  }
  return x;
}
I64 Escape(I64 n) {
  if(n<0) throw('edge');
  return n+1;
}
I64 ReturnThrough(I64 n) {
  try {
    return Escape(n);
  } catch {
    PutExcept;
    n=200;
  }
  return n;
}
I64 ReturnOuter(I64 n) {
  I64 result=0;
  try {
    result=ReturnThrough(n);
  } catch {
    PutExcept;
    result=300;
  }
  return result;
}
I64 FrameCatch(I64 n) {
  I64 saved[2];
  saved[0]=17;
  saved[1]=65;
  try {
    saved[1]=MayFail(n);
  } catch {
    PutExcept;
    saved[0]+=2;
  }
  return saved[0]+saved[1];
}
