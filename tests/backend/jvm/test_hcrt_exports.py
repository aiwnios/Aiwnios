#!/usr/bin/env python3
"""Check real staged AIR image exports in the same prompt and against native ExePutS2."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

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
    persistent_cases(binary, native, env, java, options, "format-in-place", [
        ('GR_SCALE;', 1 << 32),
        ('I64 RenderTest(){U8 buf[64]; if(StrPrint(buf,"Unique.%s-%02d","Hi",7)!=buf)return 0;'
         'return buf[10]*1000+buf[11]+buf[12];}', None),
        ('RenderTest;', 48055),
        ('I64 AllocTest(){U8 *value=StrPrint(NULL,"%d",51);I64 code=value[0]*1000+value[1];'
         ' Free(value);return code;}', None), ('AllocTest;',53049),
    ], b"session 3 0 53049\ndefinitions 2")
    proc = subprocess.run([*java, "--definitions"], capture_output=True, timeout=30,
                          cwd=options["cwd"], env=options["env"],
                          input=b'U8 buf[2];\nStrPrint(buf,"ABCDE");\nbuf[0]+51;\n')
    if proc.returncode or b"StrPrint: destination is too small" not in proc.stdout or \
            b"session 1 1 51" not in proc.stdout:
        raise ValueError(f"StrPrint destination overrun: {proc.stdout!r} {proc.stderr!r}")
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


def verify_environment(jar):
    from prompt.auto_hcrt import ENVIRONMENT, environment, inventory, service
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
        for name,(owner,state,detail) in status.items():
            if state=="emitted" and detail.startswith(("checked:","graph:","cursor:")):
                data=image.read(owner+".class")
                if any(c in data for c in (b"air/runtime/Native",b"air/runtime/TaskContext",b"air/runtime/ModuleBlobs")):
                    raise ValueError("Unscoped helper in checked HCRT class "+name)
    print(f"HCRT inventory: {len(symbols)} entries, {len(policy)} host leaves excluded; clock imported safely.")


def verify_frame_guard(binary, boot, work):
    """Compile only: scalar ABI must not be a backdoor to raw guest memory."""
    source = work / "NotAFrame.HC"
    source.write_text("I64 NonFrameRead(I64 address) {return address(I64*)[0];}\n")
    output = work / "NotAFrame.class"
    exporter = HERE.parents[2] / "tools/holyc-to-jvm.py"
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
        if args.automatic:
            verify_environment(jar)
            verify_frame_guard(args.native.resolve(), args.boot.resolve(), work)
            subprocess.run([jdk / "javac", "--release", "24", "-cp", jar, "-d", isolate,
                            HERE / "prompt/CheckedExportOracle.java"], check=True, timeout=60)
            subprocess.run([*java[:-1], "aiwnios.runtime.CheckedExportOracle"], cwd=isolate,
                           env=options["env"], check=True, timeout=30)
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "graph-exports", GRAPH_CASES, b"session 5 2 51\ndefinitions 3")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "checked-exports", CHECKED_CASES, b"session 8 0 51\ndefinitions 3")
            persistent_cases(args.native.resolve(), native, env, java, options,
                             "automatic-exports", AUTOMATIC_CASES, b"session 12 1 51\ndefinitions 1")
            return
        subprocess.run([*java[:-1], "aiwnios.runtime.StorageExportOracle"], cwd=isolate,
                       env=options["env"], check=True, timeout=30)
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
