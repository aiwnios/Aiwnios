I64 Dispatch(I64 (*fp)(I64 n),I64 x) { return (*fp)(x); }
I64 GuestWork(I64 x) { I64 task=Fs(); return x*5-7+task; }
I64 GuestOther(I64 x) { I64 cpu=Gs(); return x/3+cpu; }
