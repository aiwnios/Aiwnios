I64 HostIoRoundTrip(I64 *size) {
    U8 *data;
    if (!VFsExists("payload.bin") || VFsIsDir("payload.bin")) return -1;
    if (VFsFSize("payload.bin") != 3) return -2;
    data=VFsFRead("payload.bin",size);
    if (!data || *size != 3 || data[0]!='A'||data[1]!='I'||data[2]!='R'||data[3]) return -3;
    if (!VFsFWrite("copy.bin",data,*size)) return -4;
    Free(data);
    PutS("host io from HolyC\n");
    return __GetTicksHP+__GetTicks+UnixNow;
}

I64 HostIoFrame() {
    I64 size=0;
    U8 *data=VFsFRead("payload.bin",&size);
    U8 marker[4];
    if (!data || size!=3) return -1;
    marker[0]='O';marker[1]='K';marker[2]='\n';marker[3]=0;
    PutS(marker);
    Free(data);
    return size;
}

I64 HostIoTerminal() {
    U8 *line=CmdLineGetStr("T:/> "),*empty,*eof;
    if (!line || line[0]!='2' || line[1]!='+' || line[2]!='2' || line[3]!=';' || line[4]) return -1;
    Free(line);
    empty=CmdLineGetStr("T:/> ");
    if (!empty || *empty) return -2;
    Free(empty);
    eof=CmdLineGetStr("T:/> ");
    if (!eof || *eof) return -3;
    Free(eof);
    return 3;
}
