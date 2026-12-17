//Intermediate compiler codes
	
class CIntermediateStruct
{
  U8 arg_cnt,res_cnt,type;
  Bool fpop,not_const,pad[3];
  U8 *name;
};


extern CHashClass *PrsClassNew();
//COCInit (in PrsLib.HC) calls this; declaration also keeps the bootstrap
//warning signature identical to stock (Errs:0 Warns:1711).
extern CIRNode *CirNewHead(CCmpCtrl *cc);

//
// Flat, index-based IR.  This REPLACES the old pointer-chased CRPN:CQue
// circular queue.  Nodes are arena-owned (stable addresses) but every
// structural link (prev/next/fwd) and every tree link (arg1/arg2) is an
// INTEGER INDEX into a per-CCmpCtrl CIRArray.  Each node carries a pointer
// back to its array so helpers can resolve indices without threading a
// CCodeCtrl through every call.  Index 0 is the array's sentinel; a code
// context (CCodeCtrl) allocates its own sentinel node so COCPush/Pop can
// snapshot the list by copying just that pointer.
//
// CIRNode / CIRArray are defined in KernelA.HH so that PrsLib.HC can use
// them before this file is included.

// chunked arena of C-layout CIRNode structs.  Chunks never move, so
// CIRNode* stays stable while the index directory grows.  The first 40 bytes
// of CIRArray are the C c/cir.h prefix; `node` and the arg-class arrays are
// HolyC-only tail fields.
class CIRChunk {
  CIRNode node[256];
};
#define CIR_CHUNK_N     256
#define CIR_CHUNK_BITS  8
#define CIR_CHUNK_MASK  255

// The active IR array is per CCmpCtrl.  Nested compiles push their array and
// pop it on free, so a helper that only has a CIRNode still resolves the right
// arena (CIRNode.misc2/3/4 now belong to the C backend contract).

CIRNode *CirAt(CIRArray *a,I64 idx) {
  I64 chunk=idx>>CIR_CHUNK_BITS;
  I64 slot=idx&CIR_CHUNK_MASK;
  return &a->chunk[chunk]->node[slot];
}

//Grow the arena by one inline-node chunk (and the index directory with it).
U0 CirAddChunk(CIRArray *a) {
  I64 oldcap=a->cap,oldnchunk=a->nchunk;
  I64 newcap;
  I64 i;
  if(oldcap)
    newcap=oldcap*2;
  else
    newcap=CIR_CHUNK_N;
  a->nchunk=newcap/CIR_CHUNK_N;
  a->chunk_cap=a->nchunk;
  CIRChunk **nc=MAlloc(a->nchunk*sizeof(CIRChunk *));
  if(oldnchunk)
    MemCpy(nc,a->chunk,oldnchunk*sizeof(CIRChunk *));
  Free(a->chunk);
  a->chunk=nc;
  for(i=oldnchunk;i<a->nchunk;i++)
    a->chunk[i]=CAlloc(sizeof CIRChunk);
  a->cap=newcap;
  if(oldcap) {
    CIRNode **nn=MAlloc(newcap*sizeof(CIRNode *));
    MemSet(nn,0,newcap*sizeof(CIRNode *));
    MemCpy(nn,a->node,oldcap*sizeof(CIRNode *));
    Free(a->node);
    a->node=nn;
    CHashClass **c1=MAlloc(newcap*sizeof(CHashClass *));
    MemSet(c1,0,newcap*sizeof(CHashClass *));
    MemCpy(c1,a->arg1_cls,oldcap*sizeof(CHashClass *));
    Free(a->arg1_cls);
    a->arg1_cls=c1;
    CHashClass **c2=MAlloc(newcap*sizeof(CHashClass *));
    MemSet(c2,0,newcap*sizeof(CHashClass *));
    MemCpy(c2,a->arg2_cls,oldcap*sizeof(CHashClass *));
    Free(a->arg2_cls);
    a->arg2_cls=c2;
  } else {
    a->node=MAlloc(newcap*sizeof(CIRNode *));
    MemSet(a->node,0,newcap*sizeof(CIRNode *));
    a->arg1_cls=MAlloc(newcap*sizeof(CHashClass *));
    MemSet(a->arg1_cls,0,newcap*sizeof(CHashClass *));
    a->arg2_cls=MAlloc(newcap*sizeof(CHashClass *));
    MemSet(a->arg2_cls,0,newcap*sizeof(CHashClass *));
  }
}

//Allocate one zeroed CIRNode from the chunk arena.  Indices are stable.
CIRNode *CirChunkAlloc(CIRArray *a) {
  // Match c/cir.c: n is the highest allocated index, not the node count.
  if(!a->chunk||a->n+1>=a->cap)
    CirAddChunk(a);
  I64 idx=a->n+1;
  a->n=idx;
  CIRNode *n=CirAt(a,idx);
  n->idx=idx;
  a->node[idx]=n;
  return n;
}

CIRArray *CirInit(CCmpCtrl *cc) {
  CIRArray *a=CAlloc(sizeof CIRArray);
  a->cc=cc;
  CirAddChunk(a); // sentinel lives at index 0; n stays 0 until the first node
  CIRNode *sent=CirAt(a,0);
  sent->idx=0;
  sent->ic_class=NULL;
  sent->prev=0;
  sent->next=0;
  sent->fwd=0;
  sent->order_pos=0;
  a->order_cap=64;
  a->order=MAlloc(a->order_cap*sizeof(I32));
  MemSet(a->order,0,a->order_cap*sizeof(I32));
  a->order[0]=0;
  a->n_order=1;
  cc->ir=a;
  return a;
}

//Grow the dense execution-order array so it can hold `need` entries.
//Copy the full previous allocation (`order_cap`, not `n_order`) so callers
//such as CirOrderRebuild that append before updating `a->n_order` never
//discard newly written entries when capacity doubles (e.g. 64 -> 128 -> 256).
U0 CirOrderEnsure(CCmpCtrl *cc,I64 need) {
  CIRArray *a=cc->ir;
  I64 cap;
  I32 *o;
  if(need<=a->order_cap)
    return;
  cap=a->order_cap;
  while(cap<need)
    cap=cap*2;
  o=MAlloc(cap*sizeof(I32));
  if(a->order&&a->order_cap>0)
    MemCpy(o,a->order,a->order_cap*sizeof(I32));
  Free(a->order);
  a->order=o;
  a->order_cap=cap;
}

//Append n to the end of the execution-order array.
U0 CirEmit(CCmpCtrl *cc,CIRNode *n) {
  CIRArray *a=cc->ir;
  I64 pos;
  if(!a||!n||n->order_pos>=0)
    return;
  CirOrderEnsure(cc,a->n_order+1);
  pos=a->n_order;
  a->order[pos]=n->idx;
  a->n_order=pos+1;
  n->order_pos=pos;
}

//Insert n at execution position `pos` (nodes at pos and after shift right).
U0 CirOrderInsert(CCmpCtrl *cc,I64 pos,CIRNode *n) {
  CIRArray *a=cc->ir;
  I64 i;
  if(!a||!n||pos<1||pos>a->n_order||n->order_pos>=0)
    return;
  CirOrderEnsure(cc,a->n_order+1);
  i=a->n_order;
  while(i>pos) {
    a->order[i]=a->order[i-1];
    i=i-1;
  }
  a->order[pos]=n->idx;
  a->n_order=a->n_order+1;
  n->order_pos=pos;
  i=pos+1;
  while(i<a->n_order) {
    a->node[a->order[i]]->order_pos=i;
    i=i+1;
  }
}

//Remove n from the execution-order array (HolyC compacts; C tombstones).
U0 CirOrderRemove(CCmpCtrl *cc,CIRNode *n) {
  CIRArray *a=cc->ir;
  I64 pos,i;
  if(!a||!n)
    return;
  pos=n->order_pos;
  if(pos<1||pos>=a->n_order)
    return;
  i=pos;
  while(i+1<a->n_order) {
    a->order[i]=a->order[i+1];
    i=i+1;
  }
  a->n_order=a->n_order-1;
  n->order_pos=-1;
  i=pos;
  while(i<a->n_order) {
    a->node[a->order[i]]->order_pos=i;
    i=i+1;
  }
}

//Rebuild the execution-order array from a code context's physical chain.
//The physical chain is walked from head->prev (oldest first), which is
//execution order.  All code contexts of one CCmpCtrl share this array, so
//order[] must be rebuilt at every code-entry point to contain only nodes
//owned by the active context.  `pad` is the owner tag stamped by CirNew();
//a node allocated in another context can still be physically linked here
//when that context was popped without being appended.
U0 CirOrderRebuild(CCmpCtrl *cc,CIRNode *head) {
  CIRArray *a=cc->ir;
  CIRNode *cur;
  I64 pos=1,tag;
  if(!a||!head)
    return;
  // Reserve full capacity upfront rather than relying on stale `a->n_order`
  // mid-loop; keep defensive growth with synchronized `n_order` inside.
  CirOrderEnsure(cc,a->n+2);
  a->order[0]=0;
  tag=head->idx;
  for(cur=a->node[head->prev];cur!=head;cur=a->node[cur->prev]) {
    if(cur->pad==tag) {
      if(pos+1>a->order_cap) {
        a->n_order=pos;
        CirOrderEnsure(cc,pos+1);
      }
      a->order[pos]=cur->idx;
      cur->order_pos=pos;
      pos=pos+1;
    }
  }
  a->n_order=pos;
}

CIRNode *CirNew(CCmpCtrl *cc) {
  CIRArray *a=cc->ir;
  if(!a)
    a=CirInit(cc);
  CIRNode *n=CirChunkAlloc(a);
  I64 idx=n->idx;
  n->order_pos=-1;
  //Record the code context that owns this node.  CIRNode.pad is C's union
  //alignment slot, so this costs no layout space and is invisible to the
  //backend.  COCAppend re-tags a child's nodes when it adopts them.
  n->pad=0;
  if(cc->coc.coc_ir_head)
    n->pad=cc->coc.coc_ir_head->idx;
  n->prev=idx;
  n->next=idx;
  n->fwd=0;
  n->arg1=0;
  n->arg2=0;
  n->callee=0;
  n->ic_class=NULL;
  n->ic_fun=NULL;
  n->ic_dim=NULL;
  return n;
}

//Allocate a sentinel node for one code context.  Its prev/next point at
//itself, so an empty list is head->next==head->idx.
CIRNode *CirNewHead(CCmpCtrl *cc) {
  CIRNode *h=CirNew(cc);
  //The sentinel owns itself; CirNew saw the previous context's head.
  h->pad=h->idx;
  h->prev=h->idx;
  h->next=h->idx;
  h->fwd=0;
  return h;
}

//HolyC argument type analysis (there are only three misc slots on a C node).
CHashClass *CirArg1Cls(CCmpCtrl *cc,CIRNode *n) {
  return cc->ir->arg1_cls[n->idx];
}
U0 CirSetArg1Cls(CCmpCtrl *cc,CIRNode *n,CHashClass *c) {
  cc->ir->arg1_cls[n->idx]=c;
}
CHashClass *CirArg2Cls(CCmpCtrl *cc,CIRNode *n) {
  return cc->ir->arg2_cls[n->idx];
}
U0 CirSetArg2Cls(CCmpCtrl *cc,CIRNode *n,CHashClass *c) {
  cc->ir->arg2_cls[n->idx]=c;
}

//Added by Nroot
extern U0 RPNDel(CCmpCtrl *cc,CIRNode *rpn);
extern U0 RPNAdd(CCmpCtrl *cc,CIRNode *rpn,Bool add_to_prs_stk=TRUE);
extern CIRNode *RPNAddNew(CCmpCtrl *cc,I64 type,I64 data=0,CHashClass *cls=NULL,Bool add_to_prs_stk=TRUE);
#define PEF_END_EXPR 0x1 //Same as TRUE
#define PEF_PAREN 0x2
#define PEF_ARRAY 0x4
#define PEF_ADDR_OF 0x8
#define PEF_FUN_BEFORE 0x10
#define PEF_NO_COMMA 0x20
extern Bool PrsExpression(CCmpCtrl *cc,U8 **ul=NULL,I64 flags=0,CPrsStk *_ps=NULL);
extern U8 *COCCompile(CCmpCtrl *cc,I64 *_code_size,CDbgInfo **_dbg,I64 *_type);
extern CCodeMisc *CodeMiscHashNew(CCmpCtrl *cc,CHash* h);
