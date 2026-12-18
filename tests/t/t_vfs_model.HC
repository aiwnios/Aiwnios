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

I64 McVNamespaceNext(I64 state,I64 op)
{
  // 0: absent parent, 1: empty parent, 2: parent contains SAME.DAT.
  switch(op) {
    case 0: if(!state) return 1; break; // mkdir
    case 1: if(state) return 2; break;  // write or overwrite
    case 2: if(state==2) return 1; break; // unlink
    case 3: if(state==1) return 0; break; // remove empty directory
  }
  return -1;
}

U0 McVNamespaceCheck(CDrv *dv,U8 *root,U8 **names,U8 **dirs,U8 **data,
    I64 *states,I64 trace,I64 step)
{
  CDirEntry de,*list,*node,*leaf;
  I64 i,len,attr,seen=0,want=0;
  U8 *p;
  for(i=0;i<2;i++) {
    if(states[i]) want|=1<<i;
    if(McVFind(dv,root,names[i],&de,FUF_JUST_DIRS)!=(states[i]!=0) ||
        McVFind(dv,root,names[i],&de,FUF_JUST_FILES))
      McVFail(trace,step,i,"parent lookup");
    p=McVRead(dv,dirs[i],"SAME.DAT",&len,&attr);
    if(states[i]==2) {
      if(!p || len!=2 || p[0]!=data[i][0] || p[1]!=data[i][1] || p[2]!=0)
        McVFail(trace,step,i,"parent-specific payload");
    } else if(p || len)
      McVFail(trace,step,i,"unexpected file");
    Free(p);
  }
  list=McVList("SAME.DAT",FUF_RECURSE);
  for(node=list;node;node=node->next) {
    i=0;
    if(StrCmp(node->name,names[0])) i=1;
    if(StrCmp(node->name,names[i]) || seen&(1<<i) ||
        !(node->attr&RS_ATTR_DIR) || node->parent)
      McVFail(trace,step,i,"unexpected recursive directory entry");
    seen|=1<<i;
    leaf=node->sub;
    if(states[i]==2) {
      if(!leaf || StrCmp(leaf->name,"SAME.DAT") || leaf->parent!=node ||
          leaf->next || leaf->sub || leaf->size!=2 || leaf->attr&RS_ATTR_DIR)
        McVFail(trace,step,i,"recursive child metadata");
    } else if(leaf)
      McVFail(trace,step,i,"unexpected recursive child");
  }
  DirTreeDel(list);
  if(seen!=want || StrCmp(Fs->cur_dir,root))
    McVFail(trace,step,-1,"recursive listing membership or current directory");
}

U0 RunVfsNamespaceModel()
{
  // Enumerate all legal four-action traces across two independent parents.
  // Never rely on directory order, timestamps, or host symlink semantics.
  U8 *root="/VfsNamespace",*names[2],*dirs[2],*data[2];
  I64 states[2],actions[4],enc,trace,step,i,op,next,ran=0,steps=0;
  CDrv *dv=Fs->cur_dv;
  names[0]="LEFT";
  names[1]="RIGHT";
  dirs[0]="/VfsNamespace/LEFT";
  dirs[1]="/VfsNamespace/RIGHT";
  data[0]="LX";
  data[1]="RY";
  DirMk("T:/VfsNamespace");
  if(!Cd("T:/VfsNamespace"))
    McVFail(-1,-1,-1,"namespace root");
  for(trace=0;trace<4096;trace++) {
    states[0]=0;
    states[1]=0;
    enc=trace;
    for(step=0;step<4;step++) {
      actions[step]=enc%8;
      enc/=8;
      i=actions[step]/4;
      next=McVNamespaceNext(states[i],actions[step]%4);
      if(next<0) break;
      states[i]=next;
    }
    if(step==4) {
      states[0]=0;
      states[1]=0;
      for(step=0;step<4;step++) {
        i=actions[step]/4;
        op=actions[step]%4;
        switch(op) {
          case 0: McVMkdir(dv,root,names[i],0); break;
          case 1:
            if(!McVWrite(dv,dirs[i],"SAME.DAT",data[i],2,0,0))
              McVFail(trace,step,i,"namespace write");
            break;
          case 2:
            if(McVDel(dv,dirs[i],"SAME.DAT",0,FALSE,FALSE)!=1)
              McVFail(trace,step,i,"namespace unlink");
            break;
          case 3:
            if(McVDel(dv,root,names[i],0,TRUE,FALSE)!=1)
              McVFail(trace,step,i,"empty directory removal");
            break;
        }
        states[i]=McVNamespaceNext(states[i],op);
        McVNamespaceCheck(dv,root,names,dirs,data,states,trace,step);
        steps++;
      }
      for(i=0;i<2;i++) {
        if(states[i]==2)
          McVDel(dv,dirs[i],"SAME.DAT",0,FALSE,FALSE);
        if(states[i])
          McVDel(dv,root,names[i],0,TRUE,FALSE);
        states[i]=0;
      }
      McVNamespaceCheck(dv,root,names,dirs,data,states,trace,4);
      ran++;
    }
  }
  Print("VFS_NAMESPACE_PASS traces=%d transitions=%d\n",ran,steps);
}
RunVfsNamespaceModel;
