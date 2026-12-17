"""Export the original HolyC application settings stack and window helpers."""
from pathlib import Path
import re
import subprocess
import tempfile
import sys
from . import BOOT, ROOT
from .taskinit import body

HOST = "aiwnios/runtime/HcrtGraphics"
IO = "aiwnios/runtime/GuestHostIO"
GFX = "HcrtCompiledGraphics"
HEAP = "aiwnios/runtime/DataHeap"
TASK = "aiwnios/runtime/HcrtTaskRuntime"


def native_music(binary, root, out, env):
    # Snapshot the initialized HolyC value, with no live task or string pointers.
    with tempfile.TemporaryDirectory(prefix="native-music-", dir=out) as name:
        work = Path(name)
        for file in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
            (work / file).symlink_to((root / file).resolve(strict=True))
        (work / "MusicDefaults.HC").write_bytes(br"""
CMusicGlbls m;
I64 i;
MemCpy(&m,&music,sizeof(m));
m.cur_song=NULL;
m.cur_song_task=NULL;
"hcrt-music ";
for (i=0;i<sizeof(m);i++)
  "%02X",((&m)(U8 *))[i];
"\n";
ExitAiwnios(0);
""")
        run = subprocess.run([binary, "-F", "-dc", "MusicDefaults.HC"],
                             cwd=work, env=env, stdin=subprocess.DEVNULL,
                             capture_output=True, timeout=30, check=True)
        rows = re.findall(rb"^hcrt-music ([0-9A-Fa-f]+)$", run.stdout, re.M)
        if len(rows) != 1 or not 1 <= len(rows[0]) // 2 <= 4096:
            raise ValueError(f"Invalid native music state: {run.stdout[-600:]!r}")
        (out / "hcrt-music.bin").write_bytes(bytes.fromhex(rows[0].decode("ascii")))


def prepare(binary, root, out, env):
    native_music(binary, root, out, env)
    from .autocomplete_start import prepare as completion
    completion(binary,root,out,env)
    src = out / "GameSettings.HC"
    src.write_bytes(b"\n".join((
        b"""extern U0 JvmMenuError(CCmpCtrl *cc,U8 *message);
extern U0 JvmMusicLyric(U8 *word);
extern CMusicGlbls music;
extern CCntsGlbls cnts;
extern CAutoCompleteGlbls ac;
extern CWinMgrGlbls winmgr;
extern CTask *sys_winmgr_task;
extern U64 sys_semas[SEMA_SEMAS_NUM];
extern Bool JvmAutoComplete(Bool val);
Bool AutoComplete(Bool val=OFF) { return JvmAutoComplete(val); }
""",
        body("TaskSettings.HC",b"public CTaskSettings *SettingsPush("),
        body("KMisc.HC",b"F64 Ona2Freq(",b"Bool ScrnCast("),
        body("KMisc.HC",b"U0 SndRst(",b"Bool Mute("),
        body("ASnd.HC",b"public U0 SndTaskEndCB(",b'#help_index "Snd/Math'),
        body("ASnd.HC",b"public F64 tM(",b"public F64 Beat("),
        body("ASnd.HC",b"U8 *MusicSetOctave(",b"MusicSettingsRst;\n").replace(b'      "%s",word;',b"      JvmMusicLyric(word);")
            .replace(b'StrCmp(word," ")', b"(word[0]!=32 || word[1])")
            .replace(b"  if (mp_cnt>1)\n    while (LBts(&sys_semas[SEMA_TMBEAT],0))\n      PAUSE\n",b""),
        body("StrA.HC",b"U8 *LstSub(",b"I64 LstMatch("),
        body("GrPalette.HC",b"public U0 GrPaletteGet(",b"public U0 GrPaletteSet("),
        body("Win.HC",b"public U0 WinMax(",b"public Bool WinBorder("),
        body("Menu.HC",b"CMenuEntry *MenuNewSub(",b"public CMenu *MenuFile(")
            .replace(b"LexExcept",b"JvmMenuError"),
        body("Menu.HC",b"public CMenu *MenuPush(",b"public CMenu *MenuFilePush("),
        body("Menu.HC",b"public U0 MenuPop(",b"U0 DrawMenu("),
        b"""U8 *JvmMenuName(CCmpCtrl *cc) {
  if(cc->token==TK_IDENT) return cc->cur_str;
  return NULL;
}
""",
        body("Win.HC",b"public Bool WinBorder(",b"\n}\n")+b"\n}\n",
        body("WinMgr.HC",b"public U0 Refresh(",b"I64 WinQueIPMsgs("),
        (BOOT / "GameSettingsCheck.HC").read_bytes(),
    )))
    imports = {
        "CmpCtrlNew":"aiwnios/runtime/HcrtDolDoc.newLex:(JJJ)J",
        "CmpCtrlDel":"aiwnios/runtime/HcrtDolDoc.closeLex:(J)V",
        "Lex":"aiwnios/runtime/HcrtDolDoc.lex:(J)J",
        "LexExpressionI64":f"{HOST}.menuLiteral:(J)J",
        "JvmMenuError":f"{HOST}.menuError:(JJ)V",
        "StrLen":f"{HOST}.strLen:(J)J",
        "MenuDel":f"{GFX}.MenuDel:(J)V",
        "WinToTop":f"{GFX}.WinToTop:(JJ)J",
        "TaskValidate":f"{GFX}.TaskValidate:(J)J", "Suspend":f"{HOST}.settingsSuspend:(JJ)J",
        "Kill":f"{HOST}.settingsKill:(JJJ)J", "IsCmdLineMode":f"{HOST}.settingsCmdLine:()J",
        "CAlloc":f"{HEAP}.calloc:(JJ)J","Free":f"{HOST}.free:(J)V",
        "DirCur":f"{IO}.saveDirectory:(JJ)J", "Cd":f"{IO}.restoreDirectory:(JJ)J",
        "DocPut":f"{GFX}.DocPut:(J)J", "GrPaletteSet":f"{GFX}.GrPaletteSet:(J)V",
        "GrPaletteColorGet":f"{GFX}.GrPaletteColorGet:(J)J",
        "GrPaletteColorSet":f"{GFX}.GrPaletteColorSet:(JJ)V",
        "LBEqu":f"{GFX}.LBEqu:(JJJ)J",
        "WinHorz":f"{GFX}.WinHorz:(JJJ)J", "WinVert":f"{GFX}.WinVert:(JJJ)J",
        "TaskDerivedValsUpdate":f"{GFX}.TaskDerivedValsUpdate:(JJ)V",
        "BreakLock":f"{GFX}.BreakLock:(J)J", "BreakUnlock":f"{TASK}.breakUnlock:(J)J",
        "MemCpy":f"{HOST}.memCpy:(JJJ)J", "StrCpy":f"{HOST}.strCpy:(JJ)J",
        "__GetTicks":f"{IO}.ticksMillis:()J", "Yield":"aiwnios/runtime/GuestScheduler.yieldTask:()V",
        "Sleep":"HcrtGamePrimitives.Sleep:(J)V",
        "Pow":"java/lang/Math.pow:(DD)D", "SndFreq":f"{HOST}.settingsTone:(J)V",
        "JvmMusicLyric":f"{HOST}.settingsLyric:(J)V",
        "SleepUntil":f"{HOST}.waitUntilTicks:(J)V",
        "Exit":f"{HOST}.settingsExit:()V",
        "JvmAutoComplete":"HcrtAutoComplete.AutoComplete:(J)J",
    }
    data = {"text":f"{TASK}.text:()J", "music":f"{HOST}.music:()J", "cnts":f"{HOST}.counts:()J", "ac":f"{HOST}.autoComplete:()J","winmgr":f"{HOST}.winmgr:()J",
            "sys_winmgr_task":f"{HOST}.manager:()J","sys_semas":"aiwnios/runtime/HcrtKernel.semas:()J"}
    opts = [word for flag, table in (("--import",imports),("--data-import",data))
            for name,target in table.items() for word in (flag,f"{name}={target}")]
    methods = "SettingsPush,SettingsPop2,SettingsPop,GrPaletteGet,WinMax,WinBorder,MenuNewSub,MenuNew,MenuPush,MenuPop,JvmMenuName,Refresh,AutoComplete,Ona2Freq,Snd,SndRst,Beep,SndTaskEndCB,tM,LstSub,MusicSetOctave,MusicSetMeter,MusicSetNoteLen,Note2Ona,Play,MusicSettingsRst,GameSettingsCheck"
    subprocess.run([sys.executable,ROOT/"ports/jvm/tools/holyc-to-jvm.py","--module","--unsafe",
                    *opts,binary,root,src,methods,out/"HcrtGameSettings.class"],timeout=60,check=True,env=env)
