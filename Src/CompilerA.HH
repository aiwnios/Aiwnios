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

// Chunked arena for CIRNode storage.  Chunks are allocated per-CIRArray
// (hence per compile context) and never move, so CIRNode* stays stable while
// a->node (the index directory) keeps growing independently.
class CIRChunk {
  CIRChunk *next;
  CIRNode *node;
};
#define CIR_CHUNK_N 64

//Allocate one CIRNode from a's chunk arena, zeroed like CAlloc was.  Use
//CAlloc (MAlloc+MemSet) so a fresh chunk's node block is all-zero.
CIRNode *CirChunkAlloc(CIRArray *a) {
  if(!a->chunk_head || a->chunk_used>=a->chunk_cap) {
    CIRChunk *c=CAlloc(sizeof CIRChunk);
    c->node=CAlloc(CIR_CHUNK_N*sizeof(CIRNode));
    c->next=a->chunk_head;
    a->chunk_head=c;
    a->chunk_used=0;
    a->chunk_cap=CIR_CHUNK_N;
  }
  CIRNode *n=&a->chunk_head->node[a->chunk_used];
  a->chunk_used=a->chunk_used+1;
  return n;
}

CIRArray *CirInit(CCmpCtrl *cc) {
  CIRArray *a=MAlloc(sizeof CIRArray);
  a->chunk_head=NULL;
  a->chunk_used=0;
  a->chunk_cap=0;
  a->cap=64;
  a->n=0;
  a->node=MAlloc(a->cap*sizeof(CIRNode *));
  MemSet(a->node,0,a->cap*sizeof(CIRNode *));
  CIRNode *sent=CirChunkAlloc(a);
  sent->idx=0;
  sent->ir=a;
  sent->prev=0;
  sent->next=0;
  sent->fwd=0;
  sent->order_pos=0;
  a->node[0]=sent;
  a->order_cap=64;
  a->order=MAlloc(a->order_cap*sizeof(I64));
  MemSet(a->order,0,a->order_cap*sizeof(I64));
  a->order[0]=0;
  a->n_order=1;
  a->cc=cc;
  cc->ir=a;
  return a;
}

//Grow the dense execution-order array so it can hold `need` entries.
U0 CirOrderEnsure(CCmpCtrl *cc,I64 need) {
  CIRArray *a=cc->ir;
  I64 cap;
  I64 *o;
  if(need<=a->order_cap)
    return;
  cap=a->order_cap;
  while(cap<need)
    cap=cap*2;
  o=MAlloc(cap*sizeof(I64));
  MemCpy(o,a->order,a->n_order*sizeof(I64));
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

//Remove n from the execution-order array.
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
//execution order.  Code contexts share one array per CCmpCtrl, so this is
//called at code-entry points to restrict order[] to the active context.
U0 CirOrderRebuild(CCmpCtrl *cc,CIRNode *head) {
  CIRArray *a=cc->ir;
  CIRNode *cur;
  I64 pos=1;
  if(!a||!head)
    return;
  for(cur=a->node[head->prev];cur!=head;cur=a->node[cur->prev]) {
    CirOrderEnsure(cc,pos+1);
    a->order[pos]=cur->idx;
    cur->order_pos=pos;
    pos=pos+1;
  }
  a->n_order=pos;
}

CIRNode *CirNew(CCmpCtrl *cc) {
  CIRArray *a=cc->ir;
  if(!a)
    a=CirInit(cc);
  if(a->n+1>=a->cap) {
    I64 old=a->cap;
    a->cap=a->cap*2;
    CIRNode **nn=MAlloc(a->cap*sizeof(CIRNode *));
    MemCpy(nn,a->node,old*sizeof(CIRNode *));
    MemSet(nn+old,0,(a->cap-old)*sizeof(CIRNode *));
    Free(a->node);
    a->node=nn;
  }
  CIRNode *n=CirChunkAlloc(a);
  a->n=a->n+1;
  I64 idx=a->n;
  a->node[idx]=n;
  n->idx=idx;
  n->ir=a;
  n->order_pos=-1;
  n->prev=idx;
  n->next=idx;
  n->fwd=idx;
  n->arg1=idx;
  n->arg2=idx;
  return n;
}

//Allocate a sentinel node for one code context.  Its prev/next point at
//itself, so an empty list is head->next==head->idx.
CIRNode *CirNewHead(CCmpCtrl *cc) {
  CIRNode *h=CirNew(cc);
  h->prev=h->idx;
  h->next=h->idx;
  h->fwd=h->idx;
  return h;
}
//Added by Nroot
extern U0 RPNDel(CIRNode *);
extern U0 RPNAdd(CCmpCtrl *cc,CIRNode *rpn,Bool ad_to_prs_stk=TRUE);
extern CIRNode *RPNAddNew(CCmpCtrl *cc,I64 type,I64 data=0,CHashClass *cls=NULL,Bool add_to_prs_stk=TRUE);
#define PEF_END_EXPR 0x1 //Same as TRUE
#define PEF_PAREN 0x2
#define PEF_ARRAY 0x4
#define PEF_ADDR_OF 0x8
#define PEF_FUN_BEFORE 0x10
#define PEF_NO_COMMA 0x20
extern Bool PrsExpression(CCmpCtrl *cc,U8 **ul=NULL,I64 flags=0,U8 *prs_stk=NULL);
extern U8 *COCCompile(CCmpCtrl *cc,I64 *_code_size,CDbgInfo **_dbg,I64 *_type);
extern CCodeMisc *CodeMiscHashNew(CCmpCtrl *cc,CHash* h);
