U0 PrintArgs(U8 *label,...)
{
  if (argc==3)
    "RV_ARGS:%d:[%s %d %.1f %s]\n",argc,label,argv[0],argv[1](F64),argv[2];
  else
    "RV_ARGS:%d:[%s]\n",argc,label;
}
PrintArgs("mix",7,2.5,"ok");
PrintArgs("empty");
ExitAiwnios;
