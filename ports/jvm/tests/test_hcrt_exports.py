#!/usr/bin/env python3
"""Check real staged AIR image exports in the same prompt and against native ExePutS2."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from prompt.probe import persistent_cases

HERE = Path(__file__).resolve().parent

# Every pointer-returning operation is observed by identity or by guest data,
# never by comparing JVM and native addresses. A new compiler heap is created
# per line, so the *New cases also check cross-command allocation lifetime.
CASES = [
    ("I64 *a=Mat4x4IdentNew;", None),
    ("I64 *b=Mat4x4New(a);", None),
    ("I64 *c=Mat4x4MulMat4x4New(a,b);", None),
    ("Mat4x4IdentEqu(a)==a;", 1),
    ("Mat4x4RotX(a,0.)==a;", 1),
    ("Mat4x4RotY(a,0.)==a;", 1),
    ("Mat4x4RotZ(a,0.)==a;", 1),
    ("a[5];", 1 << 32),
    ("Mat4x4NormSqr65536(a);", 37838**2 + 2 * 37837**2),
    ("Mat4x4Equ(b,a)==b;", 1),
    ("Mat4x4TranslationEqu(b,5,-4,3)==b;", 1),
    ("Mat4x4TranslationAdd(b,-1,1,1)==b;", 1),
    ("Mat4x4MulMat4x4Equ(c,a,b)==c;", 1),
    ("c[3];", 4 << 32),
    ("Mat4x4Scale(c,0.5)==c;", 1),
    ("c[7];", -(3 << 31)),
    ("I64 x=2,y=-4,z=8;", None),
    ("I64 Project(){Mat4x4MulXYZ(c,&x,&y,&z);return z;}", None),
    ("Project;", 6),
    ("x*100+y*10+z;", 276),
    ("CDC context;", None),
    ("I64 SetMatrix(){DCMat4x4Set(&context,a);return context.r_norm;}", None),
    ("SetMatrix;", 4294979338),
    ("context.r==a;", 1),
    ("CD3 p,q;", None),
    ("D3Equ(&p,3.,4.)==&p;", 1),
    ("D3Copy(&q,&p)==&q;", 1),
    ("D3NormSqr(&p);", 25.0),
    ("D3DistSqr(&p,&q);", 0.0),
    ("D3MulEqu(&q,2.)==&q;", 1),
    ("D3Norm(D3Sub(&q,&q,&p));", 5.0),
    ("F64 LocalNormal(){CD3 a,b,t;D3Equ(&a,8.,6.);D3Equ(&b,5.,2.);"
     "return D3NormSqr(D3Sub(&t,&a,&b))+t.x;}", None),
    ("LocalNormal;", 28.0),
    ("CD3I32 v;", None),
    ("v.x=4;", 4),
    ("v.z=3;", 3),
    ("D3I32NormSqr(&v);", 25),
    ("I64 LocalProject(I64 n){I64 m[4][4],x=n,y=10,z=-2;Mat4x4IdentEqu(m);"
     "Mat4x4TranslationEqu(m,2,-1,3);Mat4x4MulXYZ(m,&x,&y,&z);return x*100+y*10+z;}", None),
    ("LocalProject(3);", 591),
    ("ClampI64(5,7,9);", 7),
    ("ToI64(-1.6);", -1),
    ("FloorI64(-13,5);", -15),
    ("DistSqrI64(4,3,7,5);", 13),
    ("SignI64(-123);", -1),
    ("ToF64(MaxI64(7,8));", 8.0),
    ("I64 ReleaseMatrices(){Free(a);Free(b);Free(c);return 0;}", None),
    ("ReleaseMatrices;", 0),
    ("1+;", "error"),
    ("SqrI64(7)+2;", 51),
]


# c/main.c's MemCpy is memmove. Test both directions; do not rely on
# overlap behavior of a non-overlapping native memcpy implementation.
MEMORY_CASES = [
    ("U8 x[16],y[16];", None),
    ("I64 InitBytes(){I64 i;for(i=0;i<16;i++) x[i]=i;return i;}", None),
    ("InitBytes;", 16),
    ("MemCpy(x+2,x,12)==x+2;", 1),
    ("x[2]*10000+x[12]*100+x[13];", 1011),
    ("MemCpy(x,x+2,12)==x;", 1),
    ("x[0]*10000+x[10]*100+x[11];", 1011),
    ("MemSet(y,254,16)==y;", 1),
    ("MemCmp(x,y,13);", -254),
    ("MemCmp(y,x,13);", 254),
    ("MemCmp(x,x,13);", 0),
    ("MemCpy(y,x,4)==y;", 1),
    ("MemCmp(x,y,4);", 0),
    ("MemCmp(x,y,5);", -250),
    ("MemSetU16(y+1,0x1234,2)==y+1;", 1),
    ("y[1]+y[4]*256;", 4660),
    ("y[5];", 254),
    ("MemSetU32(y+3,0x12345678,2)==y+3;", 1),
    ("y[3]+y[10]*256;", 4728),
    ("y[11];", 254),
    ("I64 words[3];", None),
    ("MemSetU64(words,0x123456789,2)==words;", 1),
    ("words[1];", 0x123456789),
    ("words[2];", 0),
    ("MemSetI64(words+1,-73,2)==words+1;", 1),
    ("words[2];", -73),
    ("MemSetU16(y,19,-1)==y;", 1),
    ("y[0];", 0),
    ("MemCmp(x,y,0);", 0),
    ("1+;", "error"),
    ("x[11]+40;", 51),
]

# Cross both root imports and emitted source bodies that call them.
CHECKED_MEMORY_CASES = [
    ('StrLen("Hello");', 5),
    ('StrCmp("A","z");', -57),
    ('StrICmp("AbCd","abcD");', 0),
    ('StrNCmp("AbCd","AbXX",2);', 0),
    ('StrNICmp("AbCd","aBcX",3);', 0),
    ('StrNCmp("A","B",0);', 0),
    ('U8 *txt=StrNew("one/two");', None),
    ('U8 *dst=CAlloc(16);', None),
    ('StrMatch("two",txt)==txt+4;', 1),
    ('StrIMatch("TwO",txt)==txt+4;', 1),
    ('StrIMatch("TwOx",txt)==NULL;', 1),
    ('StrIMatch("",txt)==txt;', 1),
    ('StrLastRem(txt,"/",dst)==dst;', 1),
    ('StrCmp("one",txt);', 0),
    ('StrCmp("two",dst);', 0),
    ('StrCpy(dst,txt)==dst;', 1),
    ('StrCpy(dst+1,dst)==dst+1;', 1),
    ('StrCmp(dst,"oone");', 0),
    ('IsDotC("Test.HC.C");', 1),
    ('IsDotZ("Test.HC.Z");', 1),
    ('IsDotZ("Test.Z");', 0),
    ('FileAttr("Test.HC.Z");', 1024),
    ('HelpIndexCnt("AC;BB;BE;A;","B");', 2),
    ('dst[0]=255;', 255),
    ('dst[1]=0;', 0),
    ('StrCmp(dst,"A");', 190),
    ('StrCmp("A",dst);', -190),
    ('StrNICmp(dst,"A",1);', 158),
    ('StrICmp("A",dst);', -158),
    ('StrNCmp("ABCD","ABC",-1);', 68),
    ('51;', 51),
]

QUEUE_CASES = [
    ("CQue q,a,b,c;", None),
    ("I64 Start(){QueInit(&q);return q.next==&q && q.last==&q;}", None),
    ("Start;", 1), ("QueCnt(&q);", 0),
    ("I64 Insert(){QueIns(&a,&q);QueInsRev(&b,&q);QueIns(&c,&q);return QueCnt(&q);}", None),
    ("Insert;", 3),
    ("q.next==&c && c.next==&a && a.next==&b && b.next==&q;", 1),
    ("q.last==&b && b.last==&a && a.last==&c && c.last==&q;", 1),
    ("I64 Unlink(){QueRem(&a);return c.next==&b && b.last==&c;}", None),
    ("Unlink;", 1), ("QueCnt(&q);", 2),
    ("I64 Empty(){QueRem(&c);QueRem(&b);return q.next==&q && q.last==&q;}", None),
    ("Empty;", 1), ("QueCnt(&q);", 0),
    ("CQue *node=CAlloc(sizeof(CQue));", None),
    ("I64 Size(){QueIns(node,&q);return QueSize(&q)==MSize(node);}", None),
    ("Size;", 1),
    ("I64 Cleanup(){QueRem(node);Free(node);return QueCnt(&q);}", None),
    ("Cleanup;", 0),
    ("1+;", "error"), ("51;", 51),
]

# Native ExePutS2 discards a bare bit intrinsic's result. Consume its
# value inside an expression so both backends must return the old bit.
BIT_CASES = [
    ("U8 bits[16];", None),
    ("Bts(bits,10)+0;", 0), ("Bts(bits,10)+0;", 1), ("Bt(bits,10)+0;", 1),
    ("LBtr(bits,10)+0;", 1), ("LBtc(bits,10)+0;", 0), ("LBEqu(bits,10,0);", 1),
    ("Btc(bits,10)+0;", 0), ("Btr(bits,10)+0;", 1),
    ("LBts(&bits[2],-8)+0;", 0), ("bits[1];", 1),
    ("LBts(bits,127)+0;", 0), ("bits[15];", 128),
    ("LBEqu(bits,127,7);", 1), ("LBtr(bits,127)+0;", 1), ("bits[15];", 0),
    ("1+;", "error"), ("51;", 51),
]


GEOMETRY_CASES = [
    ("Saw(2.25,1.);", 0.25), ("Saw(-0.25,1.);", 0.75), ("Saw(3.,0.);", 0.0),
    ("FullSaw(-0.25,1.);", 0.5), ("FullSaw(3.,0.);", 0.0), ("Caw(-0.25,1.);", 0.25),
    ("FullCaw(0.75,1.);", -0.5), ("Caw(2.,0.);", 1.0),
    ("Tri(-0.75,1.);", 0.5), ("Tri(0.5,1.);", 1.0), ("Tri(3.,0.);", 0.0),
    ("FullTri(-0.25,1.);", -1.0), ("FullTri(0.25,1.);", 1.0),
    ("tS>=0.;", 1), ("tS<=tS;", 1), ("Blink(0.);", 0), ("0<=Blink<=1;", 1),
    ("BCnt(-1);", 64), ("BCnt(0x10201);", 3),
    ("EndianU16(0x1234);", 0x3412), ("EndianU32(0x12345678);", 0x78563412),
    ("EndianI64(0x0102030405060708);", 0x0807060504030201),
    ("I64 Swaps(I64 n){I64 a=12;SwapI64(&n,&a);SwapI64(&a,&a);return n*100+a;}", None),
    ("Swaps(51);", 1251), ("Swaps(-3);", 1197),
    ("U8 b[16];", None),
    ("I64 SmallSwaps(){b[1]=7;b[9]=42;SwapU8(b+1,b+9);return b[1]*100+b[9];}", None),
    ("SmallSwaps;", 4207),
    ("I64 Wider(){SwapU16(b+1,b+3);SwapU32(b+9,b+5);return b[3]*100+b[5];}", None),
    ("Wider;", 4207),
    ("CDC context;", None), ("DCSymmetrySet(&context,1,1,1,1);", 0),
    ("DCSymmetrySet(&context,3,2,3,4);", 1), ("context.sym.snx;", 1 << 32),
    ("context.sym.sx;", 3),
    ("I64 Reflect(){I64 x=2,y=3,z=1;DCReflect(&context,&x,&y,&z);return 100*x+10*y+z;}", None),
    ("Reflect;", 431),
    ("I64 Clip(I64 x,I64 y,I64 a,I64 b){if(!ClipLine(&x,&y,&a,&b,0,0,9,9))"
     "return -1;return 1000*x+100*y+10*a+b;}", None),
    ("Clip(-2,3,11,3);", 393), ("Clip(1,1,8,7);", 1187), ("Clip(-5,3,-4,2);", -1),
    ("1+;", "error"), ("51;", 51),
]

# Calls exercising the automatic HCRT path, not seed names for the generator.
# These routines had neither a JVM binding nor an emitted body in the baseline.
AUTOMATIC_CASES = [
    ("Bcd2Bin(0);", 0),
    ("Bcd2Bin(0x19075);", 19075),
    ("Bcd2Bin(0x9876543210123456);", 9876543210123456),
    ("I64 DecodeThenAdd(U64 code,I64 extra){return Bcd2Bin(code)+extra;}", None),
    ("DecodeThenAdd(0x124,7);", 131),
    ("Note2Ona(3);", 51),
    ("Note2Ona(2,5);", 74),
    ("Ona2Note(Note2Ona(2,5));", 2),
    ("Ona2Octave(Note2Ona(2,5));", 5),
    ("Cosh(0.);", 1.0), ("Sinh(0.);", 0.0),
    ("LowPass1(0.,2.5,19.5);", 2.5),
    ("1+;", "error"),
    ("Bcd2Bin(0x51);", 51),
]


# These records have callback members; none of the calls requires invoking
# one. Exercise the generated bodies, including data links and an interior
# result, using definitions in the live guest prompt.
RECORD_CASES = [
    ("I64 RecPixels(){CDC *dc=CAlloc(sizeof(CDC));I64 n;dc->width_internal=3;dc->height=2;"
     "dc->body=CAlloc(6);dc->body[1]=7;dc->body[5]=7;n=DCColorChg(dc,7,9);DCMono(dc,9,5,3);"
     "n=n*1000+dc->body[1]*100+dc->body[2]*10+dc->body[5];Free(dc->body);Free(dc);return n;}",None),
    ("RecPixels;",2535),
    ("I64 RecRect(){CCtrl *c=CAlloc(sizeof(CCtrl));I64 n;c->scrn_right=10;c->scrn_bottom=20;"
     "n=CtrlInsideRect(c,10,20)*10+CtrlInsideRect(c,11,20);Free(c);return n;}",None),
    ("RecRect;",10),
    ("I64 RecClick(){CCtrl *c=CAlloc(sizeof(CCtrl));CCtrlBttnState *s=CAlloc(sizeof(CCtrlBttnState));"
     "I64 n;c->state=s;s->num_states=3;LeftClickCtrlBttn(c,0,0,1);n=s->state;Free(s);Free(c);return n;"
     "}",None),
    ("RecClick;",1),
    ("I64 RecOde(){CMathODE *o=CAlloc(sizeof(CMathODE));CMass *m=CAlloc(sizeof(CMass));I64 n;"
     "m->next=&o->next_mass;o->next_mass=m;o->next_spring=&o->next_spring;m->flags=1;m->num=7;"
     "ODERenum(o);ODERstInactive(o);n=m->num*10+m->flags;Free(m);Free(o);return n;}",None),
    ("RecOde;",0),
    ("I64 RecRegs(){CTask *t=CAlloc(sizeof(CTask));I64 n;"
     "n=TaskRegAddr(t,10)==&t->context_save_area[4];Free(t);return n;}",None),
    ("RecRegs;",1),
    ("I64 RecExt(){CDC *dc=CAlloc(sizeof(CDC));I64 n;DCExtentsInit(dc);n=dc->min_x==I64_MAX;Free(dc);"
     "return n;}",None),
    ("RecExt;",1),
    ("I64 RecDoc(){CDocEntry *e=CAlloc(sizeof(CDocEntry));I64 n;n=IsEditableText(e);Free(e);return n;}",None),
    ("RecDoc;",1),
    ("DCColorChg(NULL,1);","error"), ("51;",51),
]


# Native -F keeps only extern declarations of these private records. Use
# independent packed input bytes on both sides to check the real Cmp bodies.
# The separate JVM-only probe below exercises the recovered member names.
FORWARD_CASES = [
    ("I64 CmpScore(){I64 *a=CAlloc(24),*b=CAlloc(24);I64 n;*a=4;*b=19;"
     "n=OptMVCompare(a,b);Free(a);Free(b);return n;}",None),
    ("CmpScore;",15),
    ("I64 CmpSprite(){I64 *h=CAlloc(88),*n=CAlloc(88);I32 *x=CAlloc(4),*y=CAlloc(4);"
     "I64 v;*x=15;*y=9;*h=n;*n=h;n[4]=1;n[6]=x;n[7]=y;SpriteCtrlPtsMove(h,5,-2);"
     "v=*x*100+*y;Free(y);Free(x);Free(n);Free(h);return v;}",None),
    ("CmpSprite;",2007),
    ("I64 CmpMesh(){U8 *e=CAlloc(368),*p=CAlloc(68),*t=CAlloc(64);I64 n;"
     "*(e+172)(I64 *)=p;*(e+256)(I64 *)=t;*p(I64 *)=e+172;*t(I64 *)=e+256;"
     "*(t+40)(I64 *)=p;*(t+48)(I64 *)=p;*(t+56)(I64 *)=p;"
     "MeshVertexSelAll(e,1);MeshTriSelAll(e,1);MeshVertexIgnoreSet(e,1);MeshP0Offset(e,1,2,3);"
     "MeshSwapAxes(e,0,4);MeshInvertAxis(e,8);MeshColorTris(e);MeshRevTris(e);"
     "n=MeshSize(e)+100*MeshSelCnt(e)+1000*(*(p+64)(I32 *))+10000*(*(p+24)(I32 *));"
     "Free(p);Free(t);Free(e);return n;}",None),
    ("CmpMesh;",25236),
    ("I64 CmpCenter(){U8 *e=CAlloc(368);CTask *t=CAlloc(sizeof(CTask));I64 n;"
     "t->pix_width=120;t->pix_height=90;*(e+360)(I64 *)=1;MeshRecalcCxCy(t,e);"
     "n=*(e+24)(I64 *)*100+*(e+32)(I64 *);Free(e);Free(t);return n;}",None),
    ("CmpCenter;",6045),
    ("I64 CmpGlobal(){MeshClipInit;return 51;}",None),
    ("MeshSelCnt(NULL);","error"),("CmpGlobal;",51),
]


def verify_linked_reads(java,options):
    """Keep provenance through the guest parser, CIR and the live AIR emitter."""
    source = b"""I64 LimitA=7;
I16 CountA=-4;
F64 CoefA=1.5;
I64 DirectReading(){return LimitA+CountA+ToI64(CoefA);}
I64 PointerReading(I64 *p){return *p;}
DirectReading;
PointerReading(&LimitA);
LimitA=51;
CountA=-2;
CoefA=2.;
DirectReading;
Uf("DirectReading");
Uf("PointerReading");
DirectReading;
"""
    run = subprocess.run([*java, "--definitions"], input=source, check=True, timeout=30,
                         **{k: v for k, v in options.items() if k != "stdin"})
    before, _, code = run.stdout.partition(b".DirectReading()J")
    direct, _, pointer = code.partition(b".PointerReading(J)J")
    if (b"=4\n" not in before or b"=7\n" not in before or
            not pointer.endswith(b"session 9 0 51\ndefinitions 5\n") or
            direct.count(b"DataHeap$GlobalReads$Reader.readWord:()J") != 2 or
            direct.count(b"DataHeap$GlobalReads$Reader.readDouble:()D") != 1 or
            b"MethodHandle.invokeExact:()J" in direct or b"MethodHandle.invokeExact:()D" in direct or
            b"LiveDataMemory.load" in direct or b"LiveDataMemory.load:(JI)J" not in pointer):
        raise ValueError(f"Bad direct or indirect global load: {run.stdout!r}")


def verify_private_fields(java,options):
    source=(b"I64 CmpTyped(){CMeshFrame *e=CAlloc(sizeof(CMeshFrame));"
            b"CMeshEdVertex *v=CAlloc(sizeof(CMeshEdVertex));I64 n;"
            b"e->vertex_head.next=v;e->tri_head.next=&e->tri_head;v->next=&e->vertex_head;"
            b"MeshVertexSelAll(e,1);MeshP0Offset(e,1,2,3);n=MeshSize(e)+100*v->p.z;"
            b"Free(v);Free(e);return n;}\nCmpTyped;\n")
    result=subprocess.run([*java,"--definitions"],input=source,check=True,timeout=30,
                          **{k:v for k,v in options.items() if k!="stdin"})
    if not result.stdout.endswith(b"session 1 0 320\ndefinitions 1\n"):
        raise ValueError(f"Unresolved Cmp field or inline queue: {result.stdout!r}")


# These are original linked HCRT destructors, not Java implementations.
# Error cases are JVM-only. Never pass invalid addresses to a native Free.
HEAP_CASES = [
    ("CFifoU8 *ownedFifo=CAlloc(sizeof(CFifoU8));",None),
    ("U8 *child=CAlloc(24);",None),
    ("I64 GRelease(){ownedFifo->buf=child;FifoU8Del(ownedFifo);return 51;}",None),
    ("GRelease;",51), ("Free(child),1;","error"), ("Free(ownedFifo),1;","error"),
    ("I64 GDrop(){CFifoI64 *a=CAlloc(sizeof(CFifoI64));a->buf=CAlloc(32);FifoI64Del(a);return 51;}",None),
    ("GDrop;",51),
    ("I64 GEntries(){CDirEntry *a=CAlloc(sizeof(CDirEntry)),*b=CAlloc(sizeof(CDirEntry)),"
     "*c=CAlloc(sizeof(CDirEntry));a->full_name=CAlloc(8);b->full_name=CAlloc(3);"
     "a->sub=b;DirTreeDel2(a);DirEntryDel2(c);return 51;}",None),
    ("GEntries;",51),
    ("I64 GStack(){CCmpCtrl *cc=CAlloc(sizeof(CCmpCtrl));CLexFile *a=CAlloc(sizeof(CLexFile));"
     "cc->lex_prs_stk=a;LexPopNoRestore(cc);I64 ok=!cc->lex_prs_stk;Free(cc);return ok;}",None),
    ("GStack;",1),
    ("I64 GQueue(){CQueVectU8 *a=CAlloc(sizeof(CQueVectU8)),*b=CAlloc(sizeof(CQueVectU8));"
     "a->last=a->next=b;b->last=b->next=a;QueVectU8Del(a);return 51;}",None),
    ("GQueue;",51),
    ("I64 GMenus(){CMenu *a=CAlloc(sizeof(CMenu));CMenuEntry *x=CAlloc(sizeof(CMenuEntry)),"
     "*y=CAlloc(sizeof(CMenuEntry)),*z=CAlloc(sizeof(CMenuEntry));a->sub=x;x->sub=y;"
     "MenuDel(a);MenuDelSub(z);return 51;}",None),
    ("GMenus;",51),
    ("I64 GSound(){CSndData *a=CAlloc(sizeof(CSndData)),*b=CAlloc(sizeof(CSndData));"
     "a->last=a->next=b;b->last=b->next=a;b->tS=1.;SndShift(a,2.);"
     "I64 ok=a->next==a && a->last==a;Free(a);return ok;}",None),
    ("GSound;",1),
    ("I64 GFM(){CFMUncollapsedLst *a=CAlloc(sizeof(CFMUncollapsedLst)),*b=CAlloc(sizeof(CFMUncollapsedLst));"
     "a->next=b;b->name=CAlloc(8);FMDelUncollapsedLst(a);return 51;}",None),
    ("GFM;",51),
    ("I64 GBlob(){CAiwniosAOTBlob *a=CAlloc(sizeof(CAiwniosAOTBlob));"
     "CQue *x=CAlloc(sizeof(CQue)),*y=CAlloc(sizeof(CQue));x->next=x;y->next=y;"
     "a->asm_patches=x;a->to_fill=y;a->data=CAlloc(8);AiwniosAOTBlobDel(a);return 51;}",None),
    ("GBlob;",51),
    ("I64 GMembers(){CHashClass *c=CAlloc(sizeof(CHashClass));"
     "CMemberLst *m=CAlloc(sizeof(CMemberLst)),*n=CAlloc(sizeof(CMemberLst));n->str=CAlloc(6);"
     "m->str=CAlloc(13);c->member_lst_and_root=m;c->size=15;ClassMemberLstDel(c);"
     "I64 ok=!c->size && !c->member_lst_and_root;MemberLstDel(n);Free(c);return ok;}",None),
    ("GMembers;",1),
    ("I64 GHash(){CHashTable *t=CAlloc(sizeof(CHashTable));"
     "CHashSrcSym *a=CAlloc(sizeof(CHashSrcSym)),*b=CAlloc(sizeof(CHashSrcSym)),*c=CAlloc(sizeof(CHashSrcSym));"
     "t->body=CAlloc(8);a->str=CAlloc(8);a->str[0]=65;b->str=CAlloc(8);a->next=b;t->body[0]=a;"
     "I64 ok=HashRemDel(a,t) && t->body[0]==b;HashTableDel(t);HashDel(c);return ok;}",None),
    ("GHash;",1),
    ("I64 GListSize(){U8 **a=CAlloc(8),**b=CAlloc(13),**c=CAlloc(96);I64 n;*a=b;*b=c;"
     "n=LinkedLstSize(a);LinkedLstDel(a);return n;}",None),
    ("GListSize;",280), ("LinkedLstSize(NULL);",0), ("LinkedLstDel(NULL),51;",51),
    # user_data is declared as I64, not a pointer. A live numeric address
    # in this field must never create an allocation grant.
    ("CDirEntry *opaqueDir=CAlloc(sizeof(CDirEntry));",None),
    ("U8 *privateBlock=CAlloc(8);",None),
    ("I64 GForeign(){opaqueDir->user_data=privateBlock;DirEntryDel2(opaqueDir);return 1;}",None),
    ("GForeign;","error"), ("Free(privateBlock),Free(opaqueDir),51;",51),
    ("I64 GCycle(){U8 **a=CAlloc(8);*a=a;LinkedLstDel(a);return 1;}",None),
    ("GCycle;","error"), ("FifoU8Del(NULL),51;","error"), ("51;",51),
]


SEGMENT_CASES = [
    ("CArcCtrl *ArcProbeInit(){CArcCtrl *c=CAlloc(sizeof(CArcCtrl));c->min_bits=8;"
     "c->min_table_entry=256;c->free_idx=256;c->next_bits_in_use=9;c->free_limit=512;"
     "c->saved_basecode=U32_MAX;c->entry_used=1;ArcEntryGet(c);c->entry_used=1;return c;}",None),
    ("I64 ArcProbe(){CArcCtrl *a=ArcProbeInit,*b=ArcProbeInit;"
     "U8 *src=CAlloc(16),*buf=CAlloc(32),*dst=CAlloc(16),*stack=CAlloc(32);I64 i,n;"
     "for(i=0;i<12;i++)src[i]=65+(i%2);a->src_buf=src;a->src_size=12;a->dst_buf=buf;"
     "a->dst_size=128;ArcCompressBuf(a);n=ArcFinishCompression(a)+a->dst_pos*100;"
     "b->src_buf=buf;b->src_size=a->dst_pos;b->dst_buf=dst;b->dst_size=12;"
     "b->stk_base=stack;b->stk_ptr=stack;ArcExpandBuf(b);n+=b->dst_pos;"
     "for(i=0;i<12;i++)if(dst[i]!=src[i])n=-1;"
     "ArcCtrlDel(a);ArcCtrlDel(b);Free(src);Free(buf);Free(dst);return n;}",None),
    ("ArcProbe;",5413), # 54 compressed bits, 12 original bytes completely recovered
    ("I64 ArcEdge(){CArcCtrl *a=ArcProbeInit;I64 n;a->next_bits_in_use=12;a->free_limit=4096;"
     "a->free_idx=4094;ArcEntryGet(a);n=a->next_entry==&a->compress[4095];Free(a);return n;}",None),
    ("ArcEdge;",1),("ArcFinishCompression(NULL);","error"),
    ("CArcCtrl *retiredArc=CAlloc(sizeof(CArcCtrl));",None),
    ("U8 *retiredStack=CAlloc(32);",None),
    ("I64 ArcRelease(){retiredArc->stk_base=retiredStack;ArcCtrlDel(retiredArc);return 51;}",None),
    ("ArcRelease;",51),("Free(retiredStack),1;","error"),("Free(retiredArc),1;","error"),
    ("51;",51),
]


# Integration cases for combined heap, record, inline and memory imports.
# Native -F has no public CMeshFrame definition; the packed input uses
# the same queue offsets as the independent forward-record fixture.
HEAP_RECORD_CASES = [
    ("I64 GControl(){CCtrl *h=CAlloc(sizeof(CCtrl)),*c=CAlloc(sizeof(CCtrl));h->next=h->last=c;"
     "c->next=c->last=h;c->state=CAlloc(16);CtrlBttnDel(c);I64 ok=h->next==h && h->last==h;Free(h);"
     "return ok;}",None),
    ("GControl;",1),
    ("I64 GKey(){CKeyDevEntry *h=CAlloc(sizeof(CKeyDevEntry)),*c=CAlloc(sizeof(CKeyDevEntry));"
     "h->next=h->last=c;c->next=c->last=h;KeyDevRem(c);I64 ok=h->next==h && h->last==h;Free(h);return ok;}",None),
    ("GKey;",1),
    ("I64 GCD(){CDC *dc=CAlloc(sizeof(CDC));dc->body=CAlloc(24);dc->depth_buf=CAlloc(256);"
     "I64 n=DCSize(dc);Free(dc->body);Free(dc->depth_buf);Free(dc);return n;}",None),
    ("GCD;",984),
    ("I64 GOV(){CMathODE *o=CAlloc(sizeof(CMathODE));o->state=CAlloc(8);o->array_base=CAlloc(80);"
     "I64 n=ODESize(o);Free(o->state);Free(o->array_base);Free(o);return n;}",None),
    ("GOV;",664),
    ("I64 GJob(){CJob *c=CAlloc(sizeof(CJob));c->aux_str=CAlloc(8);JobDel(c);return 51;}",None),
    ("GJob;",51),
    ("I64 GJobQ(I64 k){CJob *h=CAlloc(sizeof(CJob)),*c=CAlloc(sizeof(CJob));h->next=h->last=c;"
     "c->next=c->last=h;c->aux_str=CAlloc(7);c->job_code=1;c->msg_code=2;c->aux1=19;if(k)JobQueDel(h);"
     "else SysMacroStripKey(h,19,0);I64 ok=h->next==h && h->last==h;Free(h);return ok;}",None),
    ("GJobQ(0);",1),
    ("GJobQ(1);",1),
    ("I64 GDocBuf(){CDoc *d=CAlloc(sizeof(CDoc));"
     "CDocBin *h=CAlloc(sizeof(CDocBin)),*b=CAlloc(sizeof(CDocBin));h->next=h->last=b;b->next=b->last=h;"
     "b->use_cnt=2;b->tag=CAlloc(13);b->data=CAlloc(128);DocBinDel(d,b);I64 n=b->use_cnt;DocBinDel(d,b);"
     "n=10*n+(h->next==h && h->last==h);Free(h);Free(d);return n;}",None),
    ("GDocBuf;",11),
    ("I64 GDHistory(){CDoc *d=CAlloc(sizeof(CDoc));CDocUndo *u=CAlloc(sizeof(CDocUndo));"
     "u->body=CAlloc(16);DocUndoDel(d,u);Free(d);return 51;}",None),
    ("GDHistory;",51),
    ("I64 GDop(I64 k){CDoc *d=CAlloc(sizeof(CDoc));CDocEntry *x=CAlloc(sizeof(CDocEntry));"
     "d->head.next=d->head.last=x;x->last=x->next=d;x->de_flags=1;x->tag=CAlloc(17);d->cur_entry=x;"
     "I64 n=DocEntrySize(d,x);if(k==0)DocEntryDel(d,x);if(k==1)DocDelToNum(d,1);"
     "if(k==2)DocDelToEntry(d,x,1);if(k==3)EdLineDel(d);"
     "n=10*n+(d->head.next==d && d->head.last==d && d->cur_entry==d);Free(d);return n;}",None),
    ("GDop(0);",5281),
    ("GDop(1);",5281),
    ("GDop(2);",5281),
    ("GDop(3);",5281),
    ("I64 GMesh(I64 k){U8 *e=CAlloc(368),*p=CAlloc(68),*t=CAlloc(64);I64 *a=e+172,*b=e+256;*a=a[1]=p;"
     "*b=b[1]=t;*p(I64 *)=*(p+8)(I64 *)=a;*t(I64 *)=*(t+8)(I64 *)=b;*(p+64)(I32 *)=1;*(t+36)(I32 *)=1;"
     "*(t+40)(I64 *)=p;*(t+48)(I64 *)=p;*(t+56)(I64 *)=p;if(k==0){MeshTriDel(e,t);MeshVertexDel(e,p);"
     "}if(k==1)MeshClipDel(e);if(k==2)MeshCleanUp(e);if(k==3)MeshVertexDel(e,p);"
     "I64 n=(*a==a && a[1]==a && *b==b && b[1]==b);Free(e);return n;}",None),
    ("GMesh(0);",1),
    ("GMesh(1);",1),
    ("GMesh(2);",1),
    ("GMesh(3);",1),
    ("I64 GHashed(){CHashSrcSym *h=CAlloc(sizeof(CHashSrcSym));h->str=CAlloc(11);I64 n=HashEntrySize2(h);"
     "Free(h->str);Free(h);return n;}",None),
    ("GHashed;",144),
    ("I64 GTabled(){CHashTable *t=CAlloc(sizeof(CHashTable));CHashSrcSym *h=CAlloc(sizeof(CHashSrcSym));"
     "h->str=CAlloc(11);t->body=CAlloc(8);t->body[0]=h;I64 n=HashTableSize2(t);Free(t->body);Free(h->str);"
     "Free(h);Free(t);return n;}",None),
    ("GTabled;",224),
    ("I64 GLex(){CCmpCtrl *cc=CAlloc(sizeof(CCmpCtrl));"
     "CLexFile *a=CAlloc(sizeof(CLexFile)),*b=CAlloc(sizeof(CLexFile));cc->lex_prs_stk=a;"
     "cc->lex_include_stk=b;a->last_U16=64;LexPopRestore(cc);"
     "I64 ok=!cc->lex_prs_stk && cc->last_U16==64 && b->last_U16==64;Free(b);Free(cc);return ok;}",None),
    ("GLex;",1),
    ("I64 GMems(){CHashClass *c=CAlloc(sizeof(CHashClass));CMemberLst *m=CAlloc(sizeof(CMemberLst));"
     "c->member_lst_and_root=m;m->str=CAlloc(17);I64 n=MemberLstSize(c);Free(m->str);Free(m);Free(c);"
     "return n;}",None),
    ("GMems;",272),
]


GRAPH_CASES = [
    ("I64 GTree(){CDirEntry *a=CAlloc(sizeof(CDirEntry)),*b=CAlloc(sizeof(CDirEntry)),"
     "*c=CAlloc(sizeof(CDirEntry));I64 n;a->next=b;a->attr=RS_ATTR_DIR;a->sub=c;"
     "n=FileCnt(a);Free(a);Free(b);Free(c);return n;}",None),
    ("GTree;",2), ("FileCnt(NULL);",0),
    ("I64 GFifo(){CFifoI64 *f=CAlloc(sizeof(CFifoI64));I64 *v=CAlloc(8);I64 n;"
     "f->buf=CAlloc(32);f->mask=3;FifoI64Ins(f,17);FifoI64Ins(f,31);FifoI64Rem(f,v);"
     "n=*v*100+FifoI64Cnt(f);Free(v);Free(f->buf);Free(f);return n;}",None),
    ("GFifo;",1701),
    ("I64 GList(){U8 **a=CAlloc(8),**b=CAlloc(8),**c=CAlloc(8);I64 n;*a=b;*b=c;"
     "n=LinkedLstCnt(a);Free(a);Free(b);Free(c);return n;}",None),
    ("GList;",3),
    # Invalid dereferences run only on the JVM. Neither may end the session.
    ("FifoI64Cnt(NULL);","error"), ("FileCnt(8);","error"), ("51;",51),
]


CHECKED_CASES = [
    ("StrOcc(\"banana\",'a');",3), ("StrOcc(NULL,'a');",0),
    ('HasLower("ABCd");',1), ('HashStr("A");',183019),
    ("I64 Unpack(I64 n){U8 *src=CAlloc(16);BFieldOrU32(src,3,n);"
     "I64 v=BFieldExtU32(src,3,7);Free(src);return v;}",None),
    ("Unpack(71);",71),
    ("I64 StackProbe(){CPrsStk *s=CAlloc(sizeof(CPrsStk));PrsPush(s,9);PrsPush2(s,8);"
     "PrsPush3(s,7);I64 n=PrsPop(s)*100+PrsPop2(s)*10+PrsPop3(s);Free(s);return n;}",None),
    ("StackProbe;",987),
    ("I64 JvmMod(){U64 k=31;U64 n=ModU64(&k,7);return n*100+k;}",None),
    ("JvmMod;",304), ("51;",51),
]


CONTROL_CASES = [
    ("I64 JvmCases(I64 k){I64 x=1;switch(k){start: x+=10;"
     "case -5 ... -2: x+=2;break;case 5 ... 2: x+=3;break;end: x+=40;"
     "default: x+=2;}return x;}", None),
    ("JvmCases(-5);", 55), ("JvmCases(-2);", 55), ("JvmCases(-1);", 3),
    ("JvmCases(2);", 56), ("JvmCases(5);", 56), ("JvmCases(6);", 3),
    ("I64 JvmBytes(I64 v,I64 k){I64 save=0;SwapI64(&save,&v);switch(save.u8[k]){"
     "start: case 2*2: return 41;case 7: break;end: return 42;}return 43;}", None),
    ("JvmBytes(0x0704,0);", 41), ("JvmBytes(0x0704,1);", 42), ("JvmBytes(0x0704,2);", 43),
    ("I64 JvmNested(I64 a,I64 b){switch(a++){case 1: switch(b){case 4:return a+3;}break;"
     "case 3:return 17;}return a;}", None),
    ("JvmNested(1,4);", 5), ("JvmNested(1,3);", 2), ("JvmNested(3,5);", 17), ("JvmNested(4,4);", 5),
    ("I64 JvmCallbackAddress(){return &SndTaskEndCB!=NULL && &SndTaskEndCB==&SndTaskEndCB;}", None),
    ("JvmCallbackAddress;", 1),
    ("51;", 51),
]


# A self-call and a typed adapter in one function must use distinct slots.
# The stale ordinal scheme either passed the wrong number of arguments to
# the first adapter or silently called the wrong target when arities matched.
RECURSIVE_CASES = [
    ("U0 Bump(CDC *dc,I64 *x,I64 *y,I64 *z){*x+=1;return;}", None),
    ("I64 Nested(I64 n){CDC dc;I64 x=2,y=0,z=0;dc.transform=&Bump;"
     "if(n==0){(*dc.transform)(&dc,&x,&y,&z);return x;}return Nested(n-1)+1;}", None),
    ("Nested(4);", 7),
    ("I64 Reuse(I64 n){return Nested(n)+Nested(n+1);}", None),
    ("Reuse(4);", 15),
]


def prompt_directives(binary, native, env, java, options):
    # The body executes at compile time, including in an unfinished
    # function. A second include must not re-enter the guarded body.
    for root in (native, options["cwd"]):
        source = root / "Directives"
        source.mkdir()
        (source / "Guard.HC").write_text(
            '#ifndef JVM_GUARD\n#define JVM_GUARD\n'
            '#exe {Cd(__DIR__); preCounter+=5;};;\n'
            '#include "Child"\n#endif\n')
        (source / "Child.HC").write_text(
            '#if __CMD_LINE__\nNotExpected;\n#else\npreCounter+=9;\n#endif\n')
        (source / "Start.HC").write_text(
            '#include "T:/Directives/Guard.HC"\n#include "T:/Directives/Guard.HC"\n'
            'I64 Pending(I64 a){I64 x=a+1; #exe {preCounter+=10;}; return x*2;}\n'
            'preCounter;\n')
    persistent_cases(binary, native, env, java, options, "prompt-directives", [
        ('I64 preCounter=1;', None), ('#include "T:/Directives/Start.HC";', 25),
        ('Pending(6);', 14), ('preCounter;', 25),
        ('#include "Child";', 34), ('preCounter;', 34),
        ('#exe {NotDefinedHere;}', 'error'), ('21*2+9;', 51),
    ], b"session 10 1 51\ndefinitions 2")
    persistent_cases(binary, native, env, java, options, "dynamic-defines", [
        ('TEXT_ROWS*FONT_HEIGHT==GR_HEIGHT;', 1), ('TEXT_COLS*FONT_WIDTH==GR_WIDTH;', 1),
        ('WIG_TASK_DFT;', 0x52f3ff),
        ('sprite_elem_base_sizes[SPT_MESH]==sizeof(CSpriteMeshU8s);', 1),
        ('DefineLstLoad("MENU_ITEMS","Edit\\0@skip\\0Play\\0")!=NULL;', 1),
        ('DefineCnt("MENU_ITEMS");', 2), ('*DefineSub(1,"MENU_ITEMS");', ord("P")),
        ('DefineSub(2,"MENU_ITEMS")==NULL;', 1), ('DefineSub(-1,"MENU_ITEMS")==NULL;', 1),
        ('*Define("MENU_ITEMS");', ord("E")),
        ('DefineLoad("TWENTY","2*10")!=NULL;', 1), ('TWENTY+1;', 21),
        ('I64 InitMacro(){DefinePrint("HALF","%12.9f",7.25);return 17;}', None),
        ('InitMacro;', 17), ('ToI64(4*HALF);', 29),
        ('1+;', 'error'), ('TWENTY+ToI64(4*HALF)+DefineCnt("MENU_ITEMS");', 51),
    ], b"session 15 1 51\ndefinitions 1")
    persistent_cases(binary, native, env, java, options, "pointer-strides", [
        ('I64 PointerStride(){I32 a[5]; I32 *p=a; *p++=10; *p++=20; *++p=30; *--p=40;'
         '*p--=50;return a[0]+a[1]+a[2]+a[3];}', None),
        ('PointerStride;', 110),
        ('I64 CastStride(){I64 a[2]; U8 *p=a; *p(I32 *)++=21; *p(I32 *)++=30;'
         'return a(I32 *)[0]+a(I32 *)[1];}', None), ('CastStride;', 51),
        ('I64 Back(){I64 a[3];I64 *p=a+2; *p--=3;*p--=4;*p=10;'
         'return a[0]*100+a[1]*10+a[2];}', None), ('Back;', 1043),
    ], b"session 3 0 1043\ndefinitions 3")
    for root in (native, options["cwd"]):
        folder = root / "Chapter"
        folder.mkdir()
        (folder / "Two.DD").write_bytes(b"xx")
        (folder / "One.DD").write_bytes(b"x")
        (folder / "Other.TXT").write_bytes(b"xx")
        # At least four hits ensure QSortI64 recurses regardless of VFS order.
        for size, name in enumerate(("Code.HC", "Input.IN", "Build.PRJ", "Image.GR"), 3):
            (folder / name).write_bytes(b"x" * size)
    persistent_cases(binary, native, env, java, options, "directory-records", [
        ('class WideRecord {I64 n[11];};', None), ('WideRecord rowsWide[4];', None),
        ('I64 Stride88(){WideRecord *p=rowsWide; p++; p->n[1]=7; (++p)->n[1]=9; p--; '
         'return p->n[1]+rowsWide[2].n[1];}', None),
        ('I64_MIN;', -(1 << 63)), ('I32_MIN;', -(1 << 31)), ('I16_MIN;', -32768), ('I8_MIN;', -128),
        ('Stride88;', 16), ('sizeof(WideRecord);', 88),
        ('I64 ListEntries(){CDirEntry *d=FilesFind("Chapter/*.DD*"),*e=d; I64 i=0;'
         'while(e){i=i*10+e->size;e=e->next;} DirTreeDel(d); return i;}', None),
        ('ListEntries;', 12),
        ('I64 SkipOne(){CDirEntry *d=FilesFind("Chapter/*.DD*;!Two.*");I64 i=d->name[0];'
         'DirTreeDel(d);return i;}', None), ('SkipOne;', ord("O")),
        ('U8 *title=StrNew("Three.DD.Z");', None), ('U8 ext[16];', None),
        ('FileExtRem(title,ext)==ext;', 1), ('ext[3];', ord("Z")), ('title[5];', 0),
        ('WildMatch("Sprite.HC","Spri?e.*");', 1), ('Unix2CDate(0);', 3090344665154992),
        ('I64 FreeTitle(){Free(title);return 51;}', None), ('FreeTitle;', 51),
    ], b"session 14 0 51\ndefinitions 7")
    persistent_cases(binary, native, env, java, options, "directory-filters", [
        ('I64 SelectFiles(I64 flags){CDirEntry *d=FilesFind("Chapter/*",flags),*e=d;I64 n=0;'
         'while(e){n=n*10+e->size;e=e->next;}DirTreeDel(d);return n;}', None),
        ('SelectFiles(FUF_JUST_DD);', 12345), ('SelectFiles(FUF_JUST_TXT);', 123452),
        ('SelectFiles(FUF_JUST_SRC);', 345), ('SelectFiles(FUF_JUST_JIT);', 3),
        ('SelectFiles(FUF_JUST_AOT);', 35), ('SelectFiles(FUF_JUST_GR);', 6),
        ('SelectFiles(FUF_JUST_GR|FUF_JUST_JIT);', 0),
        ('CDirEntry *dirOwned=FilesFind("Chapter/*.DD*;!Two.*");', None),
        ('dirOwned->name[0];', ord("O")),
        ('I64 DropDir(){DirTreeDel(dirOwned);return 51;}', None), ('DropDir;', 51),
    ], b"session 9 0 51\ndefinitions 3")
    persistent_cases(binary, native, env, java, options, "format-in-place", [
        ('GR_SCALE;', 1 << 32),
        ('I64 RenderTest(){U8 buf[64]; if(StrPrint(buf,"Unique.%s-%02d","Hi",7)!=buf)return 0;'
         'return buf[10]*1000+buf[11]+buf[12];}', None),
        ('RenderTest;', 48055),
        ('I64 AllocTest(){U8 *value=StrPrint(NULL,"%d",51);I64 code=value[0]*1000+value[1];'
         ' Free(value);return code;}', None), ('AllocTest;',53049),
        ('I64 MixedFmt(){U8 buf[64]; if(StrPrint(buf,"%s:%X:%b:%*.*f","Hi",31,5,7,3,7.25)!=buf)'
         'return 0;return StrCmp(buf,"Hi:1F:101:  7.250")==0;}', None), ('MixedFmt;', 1),
        # Cross both STR_LEN and the rounded MSize capacity used by SPutChar.
        ('I64 GrowFmt(){U8 *s=StrPrint(NULL,"%h300c",65);I64 len=StrLen(s);Free(s);return len;}', None),
        ('GrowFmt;', 300),
    ], b"session 5 0 300\ndefinitions 4")
    # Caller-owned allocations keep their requested size, even if MSize is larger.
    proc = subprocess.run([*java, "--definitions"], capture_output=True, timeout=30,
                          cwd=options["cwd"], env=options["env"],
                          input=(b'U8 buf[2];\nStrPrint(buf,"ABCDE");\n'
                                 b'U8 *small=MAlloc(3);\nsmall[0]=65;\nsmall[1]=65;\nsmall[2]=65;\n'
                                 b'StrPrint(small,"XYZ");\n"%s",small;\nStrPrint(NULL,"%d");\n'
                                 b'"binary %b then %*.*f\\n",5,7,3,7.25;\n'
                                 b'RegWrite("Game/Fmt","I64 outValue=%b;",5);\nRegExe("Game/Fmt");\n'
                                 b'outValue;\nbuf[0]+small[0]+small[2];\n'))
    if (proc.returncode or proc.stdout.count(b"StrPrint: destination is too small") != 2 or
            b"Unterminated guest string" not in proc.stdout or
            b"HolyC throw (0x746e697250727453)" not in proc.stdout or
            b"binary 101 then   7.250\n" not in proc.stdout or b"=101\n" not in proc.stdout or
            b"session 8 4 130" not in proc.stdout):
        raise ValueError(f"Stock formatter bounds/recovery: {proc.stdout!r} {proc.stderr!r}")
    # Generate two real compressed archives with the reference implementation.
    # Both cross code-width boundaries and recycle dictionary entries. Compare
    # every byte, not just sizes or a magic prefix.
    archive = []
    for kind in (7, 8):
        plain = bytes((i * 13 + (i // 333)) % (1 << kind) for i in range(120000))
        for root in (native, options["cwd"]):
            (root / f"Raw{kind}.BIN").write_bytes(plain)
        archive.append(f'PackFile("Raw{kind}.BIN","Packed{kind}.BIN.Z");\n')
    (native / "Pack.HC").write_text(
        'U0 PackFile(U8 *src,U8 *dst){I64 n;U8 *data=FileRead(src,&n);FileWrite(dst,data,n);Free(data);}\n'
        + ''.join(archive) + 'ExitAiwnios(0);\n')
    subprocess.run([binary, "-F", "-dc", "Pack.HC"], cwd=native, env=env, check=True,
                   stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
    for kind in (7,8):
        path = native / f"Packed{kind}.BIN.Z"
        data = path.read_bytes()
        if data[16] != kind - 5:
            raise ValueError(f"Native archive did not use {kind}-bit coding")
        (options["cwd"] / path.name).write_bytes(data)
    persistent_cases(binary, native, env, java, options, "read-find", [
        ('FileFind("Chapter",NULL,FUF_JUST_DIRS);', 1),
        ('FileFind("Chapter",NULL,FUF_JUST_FILES);', 0),
        ('FileFind("Chapter/One.DD.Z");', 1),
        ('FileFind("Packed8.BIN",NULL,0);', 0),
        ('FileFind("Packed8.BIN");', 1),
        ('I64 FindOne(){CDirEntry de;I64 n;if(!FileFind("Chapter/One.DD",&de))return -1;'
         'n=de.size+de.name[0]+de.full_name[3];Free(de.full_name);'
         'if(FileFind("Chapter/Never.DD",&de))return -2;return n+de.size;}',None),
        ('FindOne;', 1 + ord("O")+ord("C")),
        ('I64 MatchArchive(U8 *a,U8 *b){I64 nx,ny,attr;U8 *x=FileRead(a,&nx,&attr),*y=FileRead(b,&ny);'
         'I64 ok=(nx==120000)&&(nx==ny)&&(attr&RS_ATTR_COMPRESSED)&&!x[nx]&&!y[ny]&&!MemCmp(x,y,nx);'
         'Free(x);Free(y);return ok;}',None),
        ('MatchArchive("Packed7.BIN","Raw7.BIN");', 1),
        ('Cd("Chapter");', 1),
        ('FileFind("Packed7.BIN.Z");', 0),
        ('FileFind("Packed7.BIN.Z",NULL,FUF_SCAN_PARENTS);', 1),
        ('MatchArchive("Packed8.BIN","Raw8.BIN");', 1),
        ('FileFind("Two.DD");', 1),
        ('I64 NotHere(){I64 n=1,a=1;U8 *p=FileRead("FileMissing.DD",&n,&a);return n+a+(p!=NULL);}',None),
        ('NotHere;',0),
    ], b"session 13 0 0\ndefinitions 3")
    # Guest I/O rejects malformed payloads before native-address access.
    (options["cwd"] / "Broken.BIN.Z").write_bytes(data[:-1])
    (options["cwd"] / "Code.BIN.Z").write_bytes(data[:17] + b"\xff\xff" + data[19:])
    proc = subprocess.run([*java, "--definitions"], capture_output=True, timeout=30,
                          cwd=options["cwd"], env=options["env"],
                          input=b'FileRead("Broken.BIN");\nFileRead("Code.BIN");\n21*2+9;\n')
    if proc.returncode or b"Invalid HolyC archive header" not in proc.stdout or \
            b"Invalid initial HolyC archive symbol" not in proc.stdout or b"session 1 2 51" not in proc.stdout:
        raise ValueError(f"Invalid archive handling: {proc.stdout!r} {proc.stderr!r}")
    # Path resolution inside a compile-time block must use exactly the
    # same guest mount rules as an ordinary include.
    (options["cwd"] / "outside-link.HC").symlink_to(native / "Directives" / "Child.HC")
    try:
        proc = subprocess.run([*java, "--definitions"], capture_output=True, timeout=30,
                              cwd=options["cwd"], env=options["env"],
                              input=b'#exe { #include "T:/outside-link.HC"; }\n#exe { 10;\n'
                                    b'FilesFind("T:/outside-link.HC/*.DD");\nFileFind("T:/outside-link.HC");\n'
                                    b'FileRead("T:/outside-link.HC");\n21*2+9;\n')
        if proc.returncode or b"Guest path uses a symlink" not in proc.stdout or \
                b"Missing '}' after #exe" not in proc.stdout or b"Cannot enumerate the guest directory" not in proc.stdout or \
                b"session 2 5 51" not in proc.stdout:
            raise ValueError(f"Prompt directive rejection/recovery: {proc.stdout!r} {proc.stderr!r}")
    finally:
        (options["cwd"] / "outside-link.HC").unlink()


def directory_launch(binary, native, env, java, options):
    # The second include is entered in another command. Resolving it
    # requires the task directory, not just the lexer's parent fallback.
    for root in (native, options["cwd"]):
        sub = root / "Launch" / "Nested"
        sub.mkdir(parents=True)
        (sub / "Start.HC").write_text(
            '#help_index "Directory check"\nCd(__DIR__);; // __DIR__\n'
            'I64 FolderCheck(){U8 *p=__DIR__,*s="__DIR__";return p[10]+s[0];}\n')
        (sub / "Next.HC").write_text('I64 LookupInCwd(){return 51;}\n')
    persistent_cases(binary, native, env, java, options, "directory-launch", [
        ('#include "T:/Launch/Nested/Start.HC";', 1),
        ('Cd("");', 1), ('Cd("NoSuchDirectory");', 0),
        ('#include "Next.HC";', None),
        ('FolderCheck;', ord("N") + ord("_")),
        ('LookupInCwd;', 51),
        ('U8 *SavedPath=DirCur();', None),
        ('Cd("..");', 1), ('SavedPath[10];', ord("N")),
        ('I64 FreeSavedPath(){Free(SavedPath);return 51;}', None), ('FreeSavedPath;', 51),
        ('Cd();', 1), ('Cd("::/");', 1),
    ], b"session 10 0 1\ndefinitions 4")


def terminal_branches(binary, native, env, java, options):
    # Both arms return; the synthetic jump after the first return has
    # no live successor. Keep the second test's reachable join intact.
    persistent_cases(binary, native, env, java, options, "terminal-branches", [
        ('I64 SelectX(I64 x){if(x) return 7;else return 9;}', None),
        ('SelectX(1);', 7), ('SelectX(0);', 9),
        ('I64 JoinX(I64 x){I64 n;if(x){if(x>3)return 7;else return 9;}else n=12;return n;}', None),
        ('JoinX(4);', 7), ('JoinX(2);', 9), ('JoinX(0);', 12),
    ], b"session 5 0 12\ndefinitions 2")


def large_include(binary, native, env, java, options):
    source = "I64 Step0(I64 n){return n;}\n" + "".join(
        f"I64 Step{i}(I64 n){{return Step{i-1}(n)+1;}}\n" for i in range(1, 48))
    for root in (native, options["cwd"]):
        (root / "Steps.HC").write_text(source)
    # Rebuild the guest compiler context after a diagnostic. Check both
    # low and high KCAL ordinals, not merely how many declarations survived.
    persistent_cases(binary, native, env, java, options, "live-steps", [
        ('#include "T:/Steps.HC";', None),
        ('Step47(4);', 51), ('1 + ;', 'error'),
        ('Step0(11)+Step27(4)+Step47(4);', 93),
    ], b"session 2 1 93\ndefinitions 48")


CALLBACK_CASES = [
    ("U0 JvmShift(I64 *x,I64 *y,I64 *z){*x+=10;*y-=3;*z*=4;return;}", None),
    ("U0 JvmTransform(CDC *dc,I64 *x,I64 *y,I64 *z){JvmShift(x,y,z);return;}", None),
    ("U0 JvmCallTransform(CDC *dc,I64 *x,I64 *y,I64 *z){"
     "dc->transform=&JvmTransform;(*dc->transform)(dc,x,y,z);return;}", None),
    ("I64 JvmCheckTransform(){CDC dc;I64 x=2,y=7,z=3;"
     "JvmCallTransform(&dc,&x,&y,&z);"
     "return 10000*x+100*y+z;}", None),
    ("JvmCheckTransform;", 120412),
    ("I64 JvmComma(){I64 x=8;return *(x=41,&x);}", None),
    ("JvmComma;", 41),
    ("I64 JvmShortAssign(I64 skip){I64 value;if(skip || !(value=7)) return 33;return value;}", None),
    ("JvmShortAssign(0);", 7),
    ("JvmShortAssign(1);", 33),
    ("51;", 51),
]


OWNED_CASES = [
    ("I64 MemberProbe(I64 r){CMemberLst *p=MemberLstNew(r);I64 v=p->reg;Free(p);return v;}", None),
    ("MemberProbe(-12);", -12),
    ("I64 ClassProbe(){CHashClass *p=PrsClassNew();I64 v=p[3].ptr_stars_cnt*100+p[4].size;Free(p);return v;}", None),
    ("ClassProbe;", 308),
    ("I64 FunProbe(){CHashFun *p=PrsFunNew();I64 v=p[2].ptr_stars_cnt*100+p[4].size;Free(p);return v;}", None),
    ("FunProbe;", 208),
    ("CMemberLst *owned1=MemberLstNew(47);", None),
    ("owned1->reg;", 47),
    ("I64 DropOwned(){Free(owned1);return 1;}", None),
    ("DropOwned;", 1), ("DropOwned;", "error"), ("MemberProbe(51);", 51),
]


def verify_stock_bindings(java, options):
    """Check selected bodies, not just HCRT class presence in the JAR."""
    projected = {"QueInit", "QueIns", "QueInsRev", "QueRem", "QueCnt", "QueSize", "QueDel"}
    projected |= {"Print", "StrPrint", "StrPrintJoin", "GrPrint"}
    projected |= {"FileRead", "FileFind", "FilesFind", "VirtFileRead", "VirtFileFind", "VirtFilesFind"}
    automatic = {"FileExtDot", "FileExtRem", "WildMatch", "DirTreeDel", "DirEntryDel"}
    routes = {(b"hcrt-kernel", name.encode()) for name in projected}
    routes |= {(b"hcrt-automatic", name.encode()) for name in automatic}
    directory = Path(options["cwd"]) / "StockDirectory"
    directory.mkdir()
    (directory / "One.DD").write_bytes(b"one")
    (directory / "Two.DD").write_bytes(b"two")
    run = subprocess.run(
        [java[0], "-Dhcrt.verifyExports=true", *java[1:], "--session"],
        input=(
            b'U8 *title=StrNew("Three.HC"),*ext=StrNew("xxxxxxxx");\n'
            b'FileExtDot(title)==title+5;\n'
            b'FileExtRem(title,ext)==ext && !StrCmp("HC",ext) && !StrCmp("Three",title);\n'
            b'WildMatch("Sprite.HC","Spri?e.*");\n'
            b'I64 Q(){CQue h;CQue *a=CAlloc(sizeof(CQue)),*b=CAlloc(sizeof(CQue));'
            b'QueInit(&h);QueIns(a,&h);QueInsRev(b,&h);'
            b'I64 n=QueCnt(&h), ok=QueSize(&h)==MSize(a)+MSize(b);'
            b'QueRem(b);Free(b);QueDel(&h,TRUE);return 100*n+10*ok+QueCnt(&h);}\n'
            b'Q;\n'
            b'CDirEntry *d=CAlloc(sizeof(CDirEntry)),*e=CAlloc(sizeof(CDirEntry));\n'
            b'U0 D(){d->sub=e;d->full_name=StrNew("parent");e->full_name=StrNew("child");'
            b'DirTreeDel(d);DirEntryDel(NULL);}\n'
            b'D;\n'
            b'Free(e);\n'
            b'I64 Files(){CDirEntry *d=FilesFind("StockDirectory/*.DD");'
            b'I64 ok=d && d->next && !d->next->next;DirTreeDel(d);return ok;}\n'
            b'Files;\n'
            b'Unix2CDate(UnixNow-2)<=Now && Now<=Unix2CDate(UnixNow+2);\n'
            b'51;\n'
        ),
        timeout=40, **{k: v for k, v in options.items() if k != "stdin"},
    )
    selected = {
        tuple(line.split()[:2]) for line in run.stderr.splitlines()
        if line.startswith((b"hcrt-automatic ", b"hcrt-kernel "))
    }
    answers = [
        line.rsplit(b"=", 1)[-1] for line in run.stdout.splitlines()
        if b" ans=" in line
    ]
    if (
        run.returncode or routes - selected or answers != [b"1", b"1", b"1", b"210", b"0", b"1", b"1", b"51"]
        or b"Free requires a live ordinary guest allocation" not in run.stdout
    ):
        raise ValueError(f"Stock HCRT bindings: missing {sorted(routes - selected)}, output {run.stdout!r}")
    print(f"{len(routes)} formerly shadowed functions now select their generated HolyC bodies.")


def verify_define_bindings(java, options):
    """The compiler and the guest must observe the same definitions after a reset."""
    (Path(options["cwd"]) / "DefineTest.HC").write_text(
        '#define FROM_FILE 72\n*Define("FROM_FILE")==\'7\';\n')
    run = subprocess.run(
        [java[0], "-Dhcrt.verifyExports=true", *java[1:], "--definitions"],
        input=(
            b'I64 InstallList(){U8 *x=CAlloc(8);x[0]=65;x[2]=66;'
            b'DefineLstLoad("PAIR_TMP",x);Free(x);return 1;}\n'
            b'InstallList;\n*DefineSub(1,"PAIR_TMP")==66;\n'
            b'*Define("TEXT_ROWS")!=0;\n'
            b'DefineLoad("DYN_ONE","4+5")->src_link!=NULL;\nDYN_ONE;\n'
            b'DefineLoad("DYN_ONE","3*7")!=NULL;\nDYN_ONE;\n'
            b'I64 NewMacro(){DefinePrint("HALF_FLAG","%12.9f",7.25);return 17;}\n'
            b'NewMacro;\nToI64(4*HALF_FLAG);\nFs->hash_table==NULL;\n1+;\n'
            b'DYN_ONE+ToI64(4*HALF_FLAG)+DefineCnt("PAIR_TMP");\n'
            b'DefineMatch("B","PAIR_TMP")==1;\n'
            b'#include "T:/DefineTest.HC";\nFROM_FILE;\n'
        ),
        timeout=40, **{k: v for k, v in options.items() if k != "stdin"},
    )
    wanted = {b"Define", b"DefineSub", b"DefineCnt", b"DefineMatch",
              b"DefineLoad", b"DefineLstLoad", b"DefinePrint"}
    seen = {line.split()[1] for line in run.stderr.splitlines() if line.startswith(b"hcrt-kernel ")}
    answers = [int(line.rsplit(b"=", 1)[-1]) for line in run.stdout.splitlines() if b" ans=" in line]
    if (run.returncode or wanted - seen or b"session 14 1 72" not in run.stdout
            or answers != [1, 1, 1, 1, 9, 1, 21, 17, 29, 1, 52, 1, 1, 72]):
        raise ValueError(f"Stock defines: missing {sorted(wanted - seen)}, output {run.stdout!r}")
    print("Stock KDefine bindings, directive visibility, list lifetime and compiler recovery passed.")


def verify_environment(jar):
    from ports.jvm.tools.auto_hcrt import ENVIRONMENT, environment, inventory, service, heap_service
    from dataclasses import replace
    with zipfile.ZipFile(jar) as image:
        with image.open("hcrt-functions.tsv") as entry:
            source=entry.read()
        with tempfile.TemporaryDirectory() as work:
            fn=Path(work)/"functions.tsv"
            fn.write_bytes(source)
            symbols=inventory(fn)
        policy=environment(ENVIRONMENT,symbols)
        rows=[line.split("\t") for line in image.read("hcrt-auto.tsv").decode("ascii").splitlines()[1:]]
        status={name:(owner,state,detail) for name,owner,state,detail in rows}
        if len(rows)!=len(status) or status.keys()!=symbols.keys():
            raise ValueError("Incomplete automatic HCRT inventory")
        for name,(state,reason) in policy.items():
            if status[name]!=("-",state,reason) or "HcrtAuto_"+name+".class" in image.namelist():
                raise ValueError("Platform leaf was automatically emitted: "+name)
        if (status["tS"][1]!="emitted" or b"aiwnios/runtime/GuestHostIO" not in image.read("HcrtAuto_tS.class")
                or service(replace(symbols["__GetTicksHP"],result="F64:0:10"),"host-provided") is not None
                or service(symbols["__GetTicksHP"],"host-required") is not None
                or service(symbols["Free"],"host-provided") is not None):
            raise ValueError("HCRT dependency does not respect the checked service ABI")
        for name in ("DCColorChg","DCMono","CtrlInsideRect","LeftClickCtrlBttn","ODERenum",
                     "ODERstInactive","TaskRegAddr","DCExtentsInit","IsEditableText",
                     "ArcEntryGet","ArcCompressBuf","ArcFinishCompression","ArcExpandBuf","ArcCtrlDel"):
            owner,state,detail=status[name]
            if (state!="emitted" or not detail.removeprefix("data:").startswith("graph:") or
                    owner+".class" not in image.namelist()):
                raise ValueError("Unlinked typed record: "+name)
        for name in ("Free","MSize"):
            fn=symbols[name]
            if (not heap_service(fn,"host-provided") or heap_service(fn,"host-required") or
                    heap_service(replace(fn,args=("I64i:0:7:32:0:-",)),"host-provided") or
                    heap_service(replace(fn,args=("U8i:2:2:32:0:-",)),"host-provided") or
                    heap_service(replace(fn,result="F64:0:10"),"host-provided")):
                raise ValueError("Invalid heap service declaration: "+name)
        for name,service_name,helper in (("FifoI64Del","Free",b"freeOwned"),("ArcCtrlDel","Free",b"freeOwned"),
                                         ("LinkedLstSize","MSize",b"sizeOwned")):
            owner,state,detail=status[name]
            if state!="emitted" or ";heap:"+service_name+";" not in detail or helper not in image.read(owner+".class"):
                raise ValueError("Unlinked checked heap service: "+name)
        for name in ("MemberLstNew","PrsClassNew","PrsFunNew"):
            owner,state,detail=status[name]
            if (state!="emitted" or ";owned:" not in detail or
                    b"allocateResult" not in image.read(owner+".class")):
                raise ValueError("Unlinked checked constructor: "+name)
        for name,(owner,state,detail) in status.items():
            if state=="emitted" and detail.startswith(("data:","checked:","graph:","cursor:")):
                data=image.read(owner+".class")
                if any(c in data for c in (b"air/runtime/Native",b"air/runtime/TaskContext",b"air/runtime/ModuleBlobs")):
                    raise ValueError("Unscoped helper in checked HCRT class "+name)
    print(f"HCRT inventory: {len(symbols)} entries, {len(policy)} host leaves excluded; clock imported safely.")


def verify_frame_guard(binary, boot, work):
    """Compile only: scalar ABI must not be a backdoor to raw guest memory."""
    source = work / "NotAFrame.HC"
    source.write_text("I64 NonFrameRead(I64 address) {return address(I64*)[0];}\n")
    output = work / "NotAFrame.class"
    exporter = HERE.parents[2] / "ports/jvm/tools/holyc-to-jvm.py"
    run = subprocess.run([sys.executable, exporter, "--module", "--frame-only",
                          binary, boot, source, "NonFrameRead", output],
                         capture_output=True, text=True, timeout=30)
    if run.returncode == 0 or output.exists() or "not rooted in a private frame" not in run.stderr:
        raise ValueError(f"Expected JVM private-frame guard: {run.stderr[-1200:]!r}")
    print("Private-frame exporter rejected a load not derived from its frame.")



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--jdk", type=Path, required=True)
    parser.add_argument("--automatic", action="store_true",
                        help="exercise automatically emitted and linked HCRT functions")
    parser.add_argument("--boot-recovery", action="store_true",
                        help="verify a denied write in a --mode prompt image")
    parser.add_argument("--callback", action="store_true", help="compare a live CDC callback to native")
    args = parser.parse_args()
    jdk = args.jdk.resolve() / "bin"
    with tempfile.TemporaryDirectory(prefix="aiwn-hcrt-exports-") as directory:
        work = Path(directory)
        native = work / "native"
        native.mkdir()
        for name in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
            (native / name).symlink_to((args.boot / name).resolve())
        env = {k: v for k, v in os.environ.items() if not k.startswith("AIWN_")}
        env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
                   AIWN_BLOCK_BACKEND="1", AIWN_BLOCK_STRICT="1")
        isolate = work / "runtime"
        isolate.mkdir()
        jar = args.jar.resolve()
        subprocess.run([jdk / "javac", "--release", "24", "-cp", jar, "-d", isolate,
                        HERE / "prompt/PromptOracle.java", HERE / "prompt/StorageExportOracle.java"],
                       check=True, timeout=60)
        java = [jdk / "java", "-Xverify:all", "--illegal-native-access=deny",
                "-cp", os.pathsep.join(map(str, (isolate, jar))), "aiwnios.runtime.PromptOracle"]
        options = dict(cwd=isolate, env={"PATH": "", "LC_ALL": "C"},
                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if args.callback:
            terminal_branches(args.native.resolve(), native, env, java, options)
            prompt_directives(args.native.resolve(), native, env, java, options)
            directory_launch(args.native.resolve(), native, env, java, options)
            large_include(args.native.resolve(), native, env, java, options)
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "callback-recursive", RECURSIVE_CASES, b"session 2 0 15\ndefinitions 3")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "callback-exports", CALLBACK_CASES, b"session 5 0 51\ndefinitions 6")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "control-exports", CONTROL_CASES, b"session 15 0 51\ndefinitions 4")
            console = subprocess.run([*java, "--session"],
                input=(b'U0 Say(){"n=%d f=%.2f\\n",22,2.5;\'ok\';}\nSay;\n'
                       b'RegWrite("Game/Score","I64 score=%d;\\n",51);\nRegExe("Game/Score");\n'
                       b'I64 Overlap(I64 n){switch(n){case 1 ... 3:return 1;case 3:return 2;}return 0;}\n'
                       b'I64 EscapeByte(){I64 w=1;return (&w.u8[0])(I64);}\nscore;\n'),
                timeout=20, **{k: v for k,v in options.items() if k!="stdin"})
            messages=(b"n=22 f=2.50\nok", b"Overlapping switch cases", b"A local address cannot escape its frame",
                      b"session 4 2 51")
            if console.returncode or not all(message in console.stdout for message in messages):
                raise ValueError(f"Switch/console regression: {console.stdout!r} {console.stderr[-800:]!r}")
            print("HolyC print statements, registry updates, overlapping cases and local view escape checked.")
            denied = subprocess.run([*java, "--session"],
                input=(b"I64 Leak(){I64 x=1;return (0,&x)(I64);}\n"
                       b"I64 Uninit(I64 skip){I64 x;if(skip || (x=7)) return x;return 0;}\n"
                       b"U0 F(){CDC dc;I64 x=0,y=0,z=0;dc.transform=NULL;"
                       b"(*dc.transform)(&dc,&x,&y,&z);return;}\nF;\n51;\n"),
                timeout=20, **{k: v for k,v in options.items() if k!="stdin"})
            messages=(b"A local address cannot escape its frame",
                      b"Read of potentially uninitialized HolyC local",
                      b"Invalid, stale, or wrong-signature guest callback", b"=51")
            if denied.returncode or not all(message in denied.stdout for message in messages):
                raise ValueError(f"Local escape/recovery regression: {denied.stdout!r} {denied.stderr[-800:]!r}")
            print("Escaping addresses, uninitialized locals and invalid callback tokens rejected; prompt recovered.")
            return
        if args.boot_recovery:
            # Boot literals have one backing store. The JVM only lends read
            # access to them, so a denied store must leave the session usable.
            boot = subprocess.run([*java[:3], "-jar", jar, "--prompt"],
                input=(b"mon_start_days1[1]=42;\nmon_start_days1[1];\n"
                       b"ScanCode2Char(16)==NORMAL_KEY_SCAN_DECODE_TABLE[16];\n"
                       b"text.font==sys_font_std;\nsys_focus_task==Fs;\nset_bits_table[255];\n"
                       b"rev_bits_table[1];\npow10_I64[309]==1.0;\n51;\n"),
                timeout=60, **{k: v for k,v in options.items() if k!="stdin"})
            states=[line.rsplit(b"=",1)[-1] for line in boot.stdout.splitlines()
                    if line.startswith(b">") and b" ans=" in line]
            if (boot.returncode or b"Read-only HCRT data symbol" not in boot.stdout or
                    states!=[b"31",b"1",b"1",b"1",b"8",b"128",b"1",b"51"] or b"boot-prompt 51" not in boot.stdout):
                raise ValueError(f"Boot symbol recovery failed: {boot.stdout[-900:]!r} {boot.stderr[-500:]!r}")
            print("Read-only boot symbol rejected a write, preserved its value and resumed the prompt.")
            scheduler = (HERE / "prompt/Scheduler.HC").read_bytes().replace(b"ExitAiwnios(0);", b"")
            run = subprocess.run([*java[:3], "-jar", jar, "--prompt"], input=scheduler,
                timeout=30, **{k: v for k,v in options.items() if k!="stdin"})
            expected = (b"empty=0:0", b"wake=42", b"queued=1", b"scalar=42", b"alloc=42",
                        b"taskheap=42", b"borrow=43", b"spawn=42")
            lines = [line.lstrip(b">") for line in run.stdout.splitlines()]
            if run.returncode or b"Compiler:" in run.stdout or not all(x in lines for x in expected):
                raise ValueError(f"Boot scheduler failed: {run.stdout[-900:]!r} {run.stderr[-1000:]!r}")
            print("Standalone JVM prompt: scheduler callbacks, wait flags and heap access passed.")
            # Stock VFS restores a CTask directory. It must remain valid
            # after retiring the command heap and initializing the next task.
            (isolate / "VfsProbe.TXT").write_bytes(b"JVM")
            run = subprocess.run([*java[:3], "-jar", jar, "--prompt"],
                input=(b'I64 VfsProbe(){I64 n;U8 *p=FileRead("T:/VfsProbe.TXT",&n);'
                       b'I64 ok=p && n==3 && *p==74;Free(p);'
                       b'CDirEntry *d=FilesFind("T:/VfsProbe*.TXT");'
                       b'ok=ok && d && !d->next && FileFind("T:/VfsProbe.TXT");'
                       b'DirTreeDel(d);return 139*ok;}\nVfsProbe;\n'),
                timeout=30, **{k: v for k,v in options.items() if k != "stdin"})
            if run.returncode or b"=139\n" not in run.stdout or b"Second HolyC task ran exactly once" not in run.stdout:
                raise ValueError(f"Boot VFS/task lifetime failed: {run.stdout[-900:]!r} {run.stderr[-1000:]!r}")
            print("Standalone JVM prompt: stock VFS survived prompt retirement and the next HolyC task.")

            if not args.automatic:
                return
        if args.automatic:
            verify_environment(jar)
            verify_define_bindings(java, options)
            verify_stock_bindings(java, options)
            verify_frame_guard(args.native.resolve(), args.boot.resolve(), work)
            subprocess.run([jdk / "javac", "--release", "24", "-cp", jar, "-d", isolate,
                            HERE / "prompt/CheckedExportOracle.java", HERE / "prompt/OwnedResultOracle.java",
                            HERE / "prompt/HeapServiceOracle.java"],
                           check=True, timeout=60)
            subprocess.run([*java[:-1], "aiwnios.runtime.HeapServiceOracle"], cwd=isolate,
                           env=options["env"], check=True, timeout=30)
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "heap-exports", HEAP_CASES, b"session 16 5 51\ndefinitions 18")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "heap-records", HEAP_RECORD_CASES, b"session 21 0 272\ndefinitions 14")
            subprocess.run([*java[:-1], "aiwnios.runtime.OwnedResultOracle"], cwd=isolate,
                           env=options["env"], check=True, timeout=30)
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "owned-exports", OWNED_CASES, b"session 6 1 51\ndefinitions 5")
            subprocess.run([*java[:-1], "aiwnios.runtime.CheckedExportOracle"], cwd=isolate,
                           env=options["env"], check=True, timeout=30)
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "record-exports", RECORD_CASES, b"session 8 1 51\ndefinitions 7")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "forward-exports", FORWARD_CASES, b"session 5 1 51\ndefinitions 5")
            verify_private_fields(java,options)
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "checked-memory-imports", CHECKED_MEMORY_CASES, b"session 29 0 51\ndefinitions 2")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "segmented-exports", SEGMENT_CASES, b"session 4 3 51\ndefinitions 6")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "graph-exports", GRAPH_CASES, b"session 5 2 51\ndefinitions 3")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "checked-exports", CHECKED_CASES, b"session 8 0 51\ndefinitions 3")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "automatic-exports", AUTOMATIC_CASES, b"session 12 1 51\ndefinitions 1")
            return
        subprocess.run([*java[:-1], "aiwnios.runtime.StorageExportOracle"], cwd=isolate,
                       env=options["env"], check=True, timeout=30)
        verify_linked_reads(java, options)
        persistent_cases(args.native.resolve(), native, env, java, options,
                         "matrix-exports", CASES, b"session 36 1 51\ndefinitions 15")
        persistent_cases(args.native.resolve(), native, env, java, options,
                         "memory-exports", MEMORY_CASES, b"session 27 1 51\ndefinitions 4")
        persistent_cases(args.native.resolve(), native, env, java, options,
                         "queue-exports", QUEUE_CASES, b"session 12 1 51\ndefinitions 11")
        persistent_cases(args.native.resolve(), native, env, java, options,
                         "bit-exports", BIT_CASES, b"session 16 1 51\ndefinitions 1")
        persistent_cases(args.native.resolve(), native, env, java, options,
                         "geometry-exports", GEOMETRY_CASES, b"session 35 1 51\ndefinitions 7")


if __name__ == "__main__":
    main()
