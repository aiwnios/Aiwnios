// Recompile the production guest VFS functions from this checkout, rather
// than silently using whichever copies are embedded in the boot image.
#define VirtInit McVInit
#define VirtFillEntry McVFillEntry
#define VirtFileFind McVFind
#define VirtFileRead McVRead
#define VirtCd McVCd
#define VirtPrintDelete McVPrintDelete
#define VirtFilesDel McVDel
#define VirtFileWrite McVWrite
#define VirtFilesFind McVList
#define VirtMkDir McVMkdir
#include "T:/Src/FileSysVirt.HC";

U0 McVFail(I64 trace,I64 step,I64 file,U8 *why)
{
  Print("VFS_MODEL_FAIL trace=%d step=%d file=%d %s\n",trace,step,file,why);
  ExitAiwnios(1);
}

U0 RunVfsModel()
{
  // Exactly two names, each absent (0), empty (1), or two bytes (2).
  // Three mutating steps with six choices: exhaust all 216 traces.
  U8 *dir="/VfsModel",*names[2],*p;
  I64 spec[2],trace,enc,step,file,op,which,i,size,attr,n,checks=0;
  CDrv *dv=Fs->cur_dv;
  CDirEntry de;
  names[0]="A.DAT";
  names[1]="B.DAT";
  DirMk("T:/VfsModel");
  DirMk("T:/VfsModel/CHILD");
  for (trace=0;trace<216;trace++) {
    for (i=0;i<2;i++) {
      McVDel(dv,dir,names[i],0,FALSE,FALSE);
      spec[i]=0;
    }
    enc=trace;
    for (step=0;step<3;step++) {
      op=enc%6;
      enc/=6;
      file=op/3;
      which=op%3;
      if (!which) {
        n=McVDel(dv,dir,names[file],0,FALSE,FALSE);
        if(n!=(spec[file]!=0)) McVFail(trace,step,file,"delete count");
      } else {
        n=0;
        if(which==2) n=2;
        if(!McVWrite(dv,dir,names[file],"XY",n,0,0))
          McVFail(trace,step,file,"write not acknowledged");
      }
      spec[file]=which;
      if(!McVFind(dv,dir,"CHILD",&de,FUF_JUST_DIRS) ||
          McVFind(dv,dir,"CHILD",&de,FUF_JUST_FILES))
        McVFail(trace,step,-1,"unrelated directory");
      for(i=0;i<2;i++) {
        if(McVFind(dv,dir,names[i],&de,FUF_JUST_FILES)!=(spec[i]!=0))
          McVFail(trace,step,i,"existence");
        n=0;
        if(spec[i]==2) n=2;
        if(spec[i] && (de.size!=n || de.attr&RS_ATTR_DIR))
          McVFail(trace,step,i,"metadata");
        if(McVFind(dv,dir,names[i],&de,FUF_JUST_DIRS))
          McVFail(trace,step,i,"file accepted as directory");
        size=-1;
        p=McVRead(dv,dir,names[i],&size,&attr);
        if((p!=NULL)!=(spec[i]!=0) || size!=n)
          McVFail(trace,step,i,"read pointer or length");
        if(p && (p[n]!=0 || (n && (p[0]!='X' || p[1]!='Y'))))
          McVFail(trace,step,i,"read payload or terminator");
        Free(p);
        checks++;
      }
    }
  }
  Print("VFS_MODEL_PASS traces=216 transitions=648 file_checks=%d\n",checks);
}
RunVfsModel;
