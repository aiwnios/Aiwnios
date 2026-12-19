// Warm, offscreen depth-span timing. The counts and pixel/depth hash guard against skipped drawing.
I64 WasmDepthLineH(CDC *dc,I64 rounds) {
  I64 n,y,k=0;
  for (n=0;n<rounds;n++)
    for (y=0;y<dc->height;y++) {
      dc->color=(n+y)&15;
      k+=GrHLine(dc,-8+(n&15),dc->width-4+(y&7),y,8,8);
    }
  return k;
}
I64 WasmDepthLineV(CDC *dc,I64 rounds) {
  I64 n,x,k=0;
  for (n=0;n<rounds;n++)
    for (x=0;x<dc->width;x++) {
      dc->color=(n+x)&15;
      k+=GrVLine(dc,x,dc->height-3+(x&7),-9+(n&15),8,8);
    }
  return k;
}
U64 WasmDepthLineHash(CDC *dc) {
  I64 i,len=dc->width_internal*dc->height;
  U64 h=0xCBF29CE484222325;
  for (i=0;i<len;i++)
    h=(h^dc->body[i])*0x100000001B3;
  for (i=0;i<len;i++)
    h=(h^dc->depth_buf[i])*0x100000001B3;
  return h;
}
U0 WasmDepthLineBench(Bool use_alias=FALSE) {
  CDC *dc=DCNew(321,241),*owner=dc;
  if (!dc || !DCDepthBufAlloc(dc)) {
    FileWrite("/DepthLineMetrics","FAIL DC allocation",18);
    DCDel(dc);
    return;
  }
  if (use_alias && !(dc=DCAlias(owner))) {
    FileWrite("/DepthLineMetrics","FAIL alias allocation",21);
    DCDel(owner);
    return;
  }
  DCFill(dc,0);
  I64 t0,t1,t2,k0,k1,n;
  U8 *line,*out=CAlloc(4096);
  if (!out) {
    FileWrite("/DepthLineMetrics","FAIL report allocation",22);
    goto free_dc;
  }
  for (n=0;n<5;n++) {
    WasmDepthLineH(dc,8);
    WasmDepthLineV(dc,8);
  }
  for (n=0;n<7;n++) {
    t0=__GetTicksHP;
    k0=WasmDepthLineH(dc,160);
    t1=__GetTicksHP;
    k1=WasmDepthLineV(dc,160);
    t2=__GetTicksHP;
    if (k0!=12281000 || k1!=12290830) {
      StrCpy(out,"FAIL accepted pixel count");
      goto done;
    }
    line=MStrPrint("SAMPLE %d %d %d %d %d %X\n",n,t1-t0,t2-t1,k0,k1,WasmDepthLineHash(dc));
    if (!line) { StrCpy(out,"FAIL sample allocation"); goto done; }
    StrCpy(out+StrLen(out),line);
    Free(line);
  }
  StrCpy(out+StrLen(out),"PASS\n");
done:
  FileWrite("/DepthLineMetrics",out,StrLen(out));
  Free(out);
free_dc:
  if (use_alias) { dc->depth_buf=NULL; DCDel(dc); }
  DCDel(owner);
}
#ifdef DEPTH_BENCH_ALIAS
WasmDepthLineBench(TRUE);
#else
WasmDepthLineBench;
#endif
