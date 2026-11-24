U64 arr[4];
U0 Main() {
  MemSet(arr,0,32);
  "t110: Lset=%d,%d,%d,%d,%d\n",LBts(arr,1),LBts(arr,2),LBts(arr,63),LBts(arr,64),LBts(arr,65);
  "t110: Lclr=%d,%d,%d\n",LBtr(arr,2),LBtr(arr,63),LBtr(arr,64);
  "t110: Lcmp=%d,%d\n",LBtc(arr,1),LBtc(arr,64);
  "t110: Lhex=%016x,%016x\n",arr[0],arr[1];
  MemSet(arr,0,32);
  "t110: Uset=%d,%d,%d,%d,%d\n",Bts(arr,1),Bts(arr,2),Bts(arr,63),Bts(arr,64),Bts(arr,65);
  "t110: Uclr=%d,%d,%d\n",Btr(arr,2),Btr(arr,63),Btr(arr,64);
  "t110: Ucmp=%d,%d\n",Btc(arr,1),Btc(arr,64);
  "t110: Uhex=%016x,%016x\n",arr[0],arr[1];
  "t110: test U1=%d,U2=%d,U63=%d,U64=%d,U65=%d\n",Bt(arr,1),Bt(arr,2),Bt(arr,63),Bt(arr,64),Bt(arr,65);
  MemSet(arr,0,32);
  "t110: Lcmp2=%d,%d\n",LBtc(arr,1),LBtc(arr,64);
  "t110: Lfinal=%016x,%016x\n",arr[0],arr[1];
}
Main;
