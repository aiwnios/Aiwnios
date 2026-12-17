#!/usr/bin/env python3
"""Compare generated JVM HolyC drawing to the original shared SDL presenter offline."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[3]
HERE=Path(__file__).resolve().parent


def native(root):
    windows=(ROOT/"c/windows.c").read_text()
    start=windows.index("static void _UpdateScreen(char *px, int64_t w, int64_t h, int64_t w_internal) {")
    end=windows.index("#define CH_CTRLA",start)
    reference=root/"display_oracle.c"
    reference.write_text(r'''
#include <SDL.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static SDL_Surface *screen;
static SDL_Texture *screen_texture;
static SDL_Renderer *renderer;
static SDL_Rect view_port={0,0,640,480};
static void UpdateViewPort(void) {}
#define LBtr(p,b) ((void)0)
''' + windows[start:end] + r'''
static unsigned char pixels[480*659],output[480*640*3];
int main(int argc,char **argv) {
  if(argc!=2 || SDL_Init(0)) return 1;
  screen=SDL_CreateRGBSurface(0,640,480,8,0,0,0,0);
  SDL_Surface *dst=SDL_CreateRGBSurfaceWithFormat(0,640,480,32,SDL_PIXELFORMAT_RGB888);
  renderer=SDL_CreateSoftwareRenderer(dst);
  FILE *fp=fopen(argv[1],"wb");
  if (!screen || !dst || !renderer || !fp) return 2;
  for(uint64_t c=0;c<16;c++)
    GrPaletteColorSet(c, (c*3691&65535) | (c*10103&65535)<<16 | (c*257&65535)<<32);
  for(int y=0;y<480;y++) for(int x=0;x<659;x++)
    pixels[y*659+x]=(x*11+y*37+(x*y>>3))&255;
  for(int frame=0;frame<5;frame++) {
    int w,h;
    switch(frame) {
      case 0: w=640; h=480; break;
      case 1:
        for(int y=0;y<37;y++) for(int x=0;x<659;x++)
           pixels[y*659+x]=(x*23+y*19+15)&255;
        w=91; h=37; break;
      case 2: GrPaletteColorSet(15,0x0000f00f60200803ULL); w=0; h=0; break;
      case 3: w=700; h=501; break;
      default: w=-1; h=-1;
    }
    _UpdateScreen((char *)pixels,w,h,659);
    if(SDL_RenderReadPixels(renderer,NULL,SDL_PIXELFORMAT_RGB24,output,640*3)) return 3;
    if(fwrite(output,sizeof output,1,fp)!=1) return 4;
  }
  SDL_DestroyRenderer(renderer);
  SDL_FreeSurface(dst); SDL_FreeSurface(screen);
  return fclose(fp);
}
''')
    sdl=shlex.split(subprocess.check_output(["pkg-config","--cflags","--libs","sdl2"],text=True))
    executable=root/"display_oracle"
    subprocess.run(["cc","-O2",reference,"-o",executable,*sdl],check=True,timeout=60)
    expected=root/"native.rgb"
    subprocess.run([executable,expected],check=True,timeout=60)
    return expected.read_bytes()


def run(binary,boot,jdk,desktop):
    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-display-") as tmp:
        root=Path(tmp)
        expected=native(root)
        host="aiwnios/runtime/GuestDisplay"
        imports=[arg for f,m in (("DrawWindowNew","drawWindowNew:()V"),("UpdateScreen","updateScreen:(JJJJ)V"),
                                 ("ScreenUpdateInProgress","screenUpdateInProgress:()J"),
                                 ("__GrPaletteColorSet","paletteColorSet:(JJ)V"))
                 for arg in ("--import",f"{f}={host}.{m}")]
        subprocess.run([sys.executable,ROOT/"ports/jvm/tools/holyc-to-jvm.py","--module","--unsafe",*imports,
                        binary,boot,HERE/"DisplayFixture.HC","DisplayOpen,DisplayBusy,DisplayPaint",
                        root/"DisplayFixture.class"],check=True,timeout=60)
        air=ROOT/"vendor/air/runtime"
        runtime=ROOT/"ports/jvm/runtime/aiwnios/runtime"
        subprocess.run([jdk/"bin/javac","--release","22","-cp",root,"-d",root,
                        air/"java22/air/runtime/NativeCalls.java",
                        air/"java/air/runtime/NativeMemory.java",
                        *(runtime/(n+".java") for n in ("DataHeap","GuestDisplay","GuestWindow")),
                        HERE/"DisplayHostOracle.java"], check=True,timeout=60)
        received=root/"jvm.rgb"
        options=[] if desktop else ["-Djava.awt.headless=true"]
        env=dict(os.environ) if desktop else {"PATH":"","LC_ALL":"C"}
        subprocess.run([jdk/"bin/java","--illegal-native-access=deny","-Xverify:all",*options,
                        "-cp",root,"aiwnios.runtime.DisplayHostOracle",received,
                        *(["desktop"] if desktop else [])],check=True,timeout=60,env=env)
        exact=received.read_bytes()
        if len(expected)!=len(exact) or expected!=exact:
            site=next((i for i,(a,b) in enumerate(zip(expected,exact)) if a!=b),None)
            raise ValueError(f"SDL/JVM RGB mismatch at byte {site}; {len(expected)} vs {len(exact)}")
        print(f"SDL/JVM exact match: {len(exact)//3:,} RGB pixels (five 640×480 snapshots)")


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("binary",type=Path)
    cli.add_argument("boot",type=Path)
    cli.add_argument("--jdk",type=Path,required=True)
    cli.add_argument("--desktop",action="store_true",help="also open the Swing frontend on an existing display")
    args=cli.parse_args()
    run(args.binary.resolve(strict=True),args.boot.resolve(strict=True),args.jdk.resolve(strict=True),args.desktop)
