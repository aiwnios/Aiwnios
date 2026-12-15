# Tinkwanios desktop dependency inventory

Source: pinned `Misc/OSTestSuite.HC` and 262 reachable uncompressed source files. The direct calls/constants were looked up in an unmodified native Aiwnios Cranelift boot. Symbol presence does not prove compatible behavior. Strings containing guest source are included. Computed paths, indirect callbacks, compiled-out branches and opaque compressed source are not resolved.

## Direct callable names missing in stock Aiwnios

| Symbol | Suite lines | Upstream declarations | Status |
|---|---|---|---|
| `ATARep` | 2778 | Adam/Opt/Utils/Reports.HC, Kernel/BlkDev/DskATAId.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `CPURep` | 2758 | Kernel/KMisc.HC, Kernel/KernelA.HH | provided by `desktop/CpuReport.HC` |
| `CubeGame` | 1525 | Apps/Cube/Cube.HC | not linked in stock boot; assess before porting |
| `DocComment` | 518 | Adam/DolDoc/DocCom.HC, Kernel/KernelA.HH | provided by `desktop/DocComment.HC` |
| `DocUnComment` | 519 | Adam/DolDoc/DocCom.HC, Kernel/KernelA.HH | provided by `desktop/DocComment.HC` |
| `DrvView` | 2765 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `DskChk` | 2761 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `DskView` | 2773 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `FindTaskByTitle` | 1472 | Adam/TaskRep.HC, Kernel/KernelA.HH | provided by `desktop/TaskLookup.HC` |
| `GrPaint` | 190 | Adam/Gr/GrPaint.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `HeapLog` | 2738 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `HeapLogSizeRep` | 2754 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `IsFileZorNotZ` | 167, 432, 450 | Kernel/BlkDev/DskDirC.HC, Kernel/KernelA.HH | provided by `desktop/DiskExists.HC` |
| `JukeBox` | 1648 | Apps/Psalmody/JukeBox.HC | not linked in stock boot; assess before porting |
| `MemBIOSRep` | 2743 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `MemPageRep` | 2745 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `MemRep` | 2747 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `PCIRep` | 2741 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `RandRange` | 246 | Adam/AMath.HC, Kernel/KernelA.HH | provided by `desktop/Random.HC` |
| `SetScreenSaverTimeout` | 391, 395, 405, 409, 419, 423, 436, 440, 454, 458, 2807, 2815 | Adam/Gr/GrScrn.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |
| `SndWaveAddBuf` | 545 | Adam/Snd/SndWave.HC, Kernel/KernelA.HH | provided by `desktop/SndWave.HC` |
| `SndWaveCtrlDel` | 553 | Adam/Snd/SndWave.HC, Kernel/KernelA.HH | provided by `desktop/SndWave.HC` |
| `SndWaveCtrlNew` | 543 | Adam/Snd/SndWave.HC, Kernel/KernelA.HH | provided by `desktop/SndWave.HC` |
| `SysRepLite` | 2790 | Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH | not linked in stock boot; assess before porting |

## Direct callable names visible in the stock task hash

`AdamFile`, `BirthWait`, `Bt`, `Btr`, `Bts`, `CAlloc`, `Char2ScanCode`, `DCDel`, `DCNew`, `DeathWait`, `Del`, `DirMk`, `DirTreeDel`, `DocBottom`, `DocDel`, `DocMax`, `DocMenu`, `DocPrint`, `DocPut`, `DocRead`, `DrvIsWritable`, `DrvRep`, `Ed`, `FileFind`, `FileRead`, `FilesFind`, `Free`, `GodDoodle`, `GrRect`, `HashDepthRep`, `HashFind`, `InSetMs`, `Kill`, `LBtr`, `LBts`, `MStrPrint`, `MsSet`, `PostMsg`, `PostMsgWait`, `Prof`, `ProfRep`, `ProgressBarsRst`, `Refresh`, `RegDft`, `RegExe`, `RegWrite`, `Silent`, `Sleep`, `StrCmp`, `StrLen`, `StrNCmp`, `StrPrint`, `TaskRep`, `TaskValidate`, `TaskWait`, `Type`, `User`, `Who`, `XTalk`, `XTalkWait`, `ZipRep`.

## Direct constant/type names missing in stock Aiwnios

- `CSndWaveCtrl`: line(s) 535; Kernel/KernelA.HH.
- `TINKWANIOS`: line(s) 2455, 2479, 2690, 2707; Kernel/KernelA.HH.
- `UEFI_BOOT`: line(s) 31, 2736, 2752, 2769; no literal declaration found.
- `WF_SINE`: line(s) 545; Kernel/KernelA.HH.

## Direct named dynamic lookups

- `DC2Png`: line(s) 654, 662; not loaded in stock task hash; Adam/Opt/Gfx/Png.HC, Kernel/KernelA.HH.
- `FindTaskByTitle`: line(s) 1; not loaded in stock task hash; Adam/TaskRep.HC, Kernel/KernelA.HH.
- `MP3Decode`: line(s) 596; not loaded in stock task hash; Demo/Snd/Mp3.HC.
- `SndWaveAddBuf`: line(s) 538; not loaded in stock task hash; Adam/Snd/SndWave.HC, Kernel/KernelA.HH.
- `Speak`: line(s) 633; not loaded in stock task hash; Demo/Snd/TTS.HC.
- `TTSEncode`: line(s) 633; not loaded in stock task hash; Demo/Snd/TTS.HC.
- `WavPlayMem`: line(s) 559; not loaded in stock task hash; Demo/Snd/Wav.HC.
- `WavStop`: line(s) 559; not loaded in stock task hash; Demo/Snd/Wav.HC.
- `md5buf`: line(s) 491, 497; not loaded in stock task hash; Adam/Opt/Utils/MD5.HC, Kernel/KernelA.HH.

## Direct global-object member references

- `god.num_words`: line(s) 246.
- `god.words`: line(s) 246.
- `gr.scrn_saver_timeout`: line(s) 2803.
- `kbd.down_bitmap`: line(s) 791, 793, 1563, 1566, 1569, 1572, 1717, 1719, 1848, 1850, 1852, 1854.
- `kbd.new_key_timestamp`: line(s) 1469.
- `ms.pos`: line(s) 1837.
- `ms.show`: line(s) 2814, 2817.
- `ms_hard.timestamp`: line(s) 396, 410, 424, 441, 459, 1471.

## Potentially missing transitive calls

These names occur in reached files and have upstream declarations. This list is inferred, not a series of runtime or compile failures.

- `ArrayMAlloc`: used by Demo/Memory.HC; declared in Kernel/KMisc.HC, Kernel/KernelA.HH. Provided by `desktop/Arrays.HC`.
- `ArrayReAlloc`: used by Demo/Memory.HC; declared in Kernel/KMisc.HC, Kernel/KernelA.HH. Provided by `desktop/Arrays.HC`.
- `ArraySize`: used by Demo/Memory.HC; declared in Kernel/KMisc.HC, Kernel/KernelA.HH. Provided by `desktop/Arrays.HC`.
- `ArrayZero`: used by Apps/Minesweeper/Minesweeper.HC, Apps/Sokoban/Sokoban.HC, Apps/Solitaire/Solitaire.HC; declared in Kernel/KMisc.HC, Kernel/KernelA.HH. Provided by `desktop/Arrays.HC`.
- `Busy`: used by Demo/Lectures/MiniGrLib.HC; declared in Kernel/KMisc.HC, Kernel/KernelA.HH.
- `DrvUnused`: used by Demo/Dsk/UnusedSpaceRep.HC; declared in Adam/Opt/Utils/Reports.HC, Kernel/KernelA.HH.
- `GetNearestColorNum`: used by Demo/Graphics/TinkerOS/PalSort.HC; declared in Adam/Gr/PalGen.HC, Kernel/KernelA.HH.
- `GrFancyPrint`: used by Demo/FancyText.HC; declared in Adam/Gr/GrComposites.HC, Kernel/KernelA.HH.
- `GrFancyPutS`: used by Demo/TOSTheme.HC; declared in Adam/Gr/GrComposites.HC, Kernel/KernelA.HH.
- `HSV2RGB`: used by Demo/Graphics/TinkerOS/PalSort.HC; declared in Adam/Gr/PalGen.HC.
- `MemSetU8`: used by Demo/ScreenSavers/ShadowDance.HC, Demo/ScreenSavers/TDance.HC; declared in Kernel/KernelA.HH.
- `MsRaw`: used by Apps/CF2/CF2.HC; declared in Kernel/KernelA.HH, Kernel/SerialDev/Mouse.HC.
- `PaintPalInit`: used by Demo/Graphics/TinkerOS/Palette.HC; declared in Adam/Gr/GrPaint.HC.
- `PassTrace`: used by Demo/TimeIns.HC; declared in Compiler/CMisc.HC, Compiler/CompilerB.HH.
- `RGB2HSV`: used by Demo/Graphics/TinkerOS/PalSort.HC; declared in Adam/Gr/PalGen.HC.

## Direct literal file and source dependencies

| Suite lines | Kind | Guest reference | Matches in pinned tree |
|---|---|---|---|
| 661 | AdamFile | `/Adam/Opt/Gfx/Png` | Adam/Opt/Gfx/Png.HC |
| 496 | AdamFile | `/Adam/Opt/Utils/MD5` | Adam/Opt/Utils/MD5.HC |
| 3 | AdamFile | `/Adam/Opt/Utils/MakeUtils` | generated, dynamic, or unresolved |
| 393, 407, 421, 438, 456 | AdamFile | `/Demo/ScreenSavers/Default.HC.Z` | Demo/ScreenSavers/Default.HC |
| 390 | AdamFile | `/Demo/ScreenSavers/LineSand.HC.Z` | Demo/ScreenSavers/LineSand.HC |
| 418 | AdamFile | `/Demo/ScreenSavers/NewGlass.HC.Z` | Demo/ScreenSavers/NewGlass.HC |
| 453 | AdamFile | `/Demo/ScreenSavers/ShadowDance.HC.Z` | Demo/ScreenSavers/ShadowDance.HC |
| 435 | AdamFile | `/Demo/ScreenSavers/TDance.HC.Z` | Demo/ScreenSavers/TDance.HC |
| 404 | AdamFile | `/Demo/ScreenSavers/Toast.HC.Z` | Demo/ScreenSavers/Toast.HC |
| 682 | Del | `::/Tmp/OSTestPng.PNG` | generated, dynamic, or unresolved |
| 2158 | Del | `~/DemoNumBible.DD*` | generated, dynamic, or unresolved |
| 2828 | Del | `~/DemoOutPage.TXT` | generated, dynamic, or unresolved |
| 2827 | Del | `~/DemoOutPage.html` | generated, dynamic, or unresolved |
| 2110 | Del | `~/DemoPoemFwd.DD*` | generated, dynamic, or unresolved |
| 2822 | Del | `~/DemoPoemFwd.DD.Z` | generated, dynamic, or unresolved |
| 854 | Del | `~/DemoScrnShot.GR*` | generated, dynamic, or unresolved |
| 2826 | Del | `~/DemoSortedF64.DATA.Z` | generated, dynamic, or unresolved |
| 2825 | Del | `~/DemoSortedF64.DD.Z` | generated, dynamic, or unresolved |
| 2824 | Del | `~/DemoUnsortedF64.DATA.Z` | generated, dynamic, or unresolved |
| 2823 | Del | `~/DemoUnsortedF64.DD.Z` | generated, dynamic, or unresolved |
| 2821 | Del | `~/DemoWebLog.DD.Z` | generated, dynamic, or unresolved |
| 671 | DirMk | `::/Tmp` | generated, dynamic, or unresolved |
| 607 | FileRead | `::/Demo/Snd/Mission.mp3` | Demo/Snd/Mission.mp3 |
| 675 | FileRead | `::/Tmp/OSTestPng.PNG` | generated, dynamic, or unresolved |
| 572 | FilesFind | `::/Demo/Snd/*.wav*` | Demo/Snd/LRTest.wav |
| 450 | IsFileZorNotZ | `/Demo/ScreenSavers/ShadowDance.HC.Z` | Demo/ScreenSavers/ShadowDance.HC |
| 432 | IsFileZorNotZ | `/Demo/ScreenSavers/TDance.HC.Z` | Demo/ScreenSavers/TDance.HC |
| 167 | IsFileZorNotZ | `::/Demo/Graphics/TinkerOS/GPSPAL.HC` | Demo/Graphics/TinkerOS/GPSPAL.HC |
| 2713 | TSFile | `::/Demo/Asm/AsmAndC3` | Demo/Asm/AsmAndC3.HC |
| 2699 | TSFile | `::/Demo/Asm/AsmHelloWorld` | Demo/Asm/AsmHelloWorld.HC |
| 2725 | TSFile | `::/Demo/Asm/BuzzFizz` | Demo/Asm/BuzzFizz.HC |
| 2721 | TSFile | `::/Demo/Asm/DivByHand` | Demo/Asm/DivByHand.HC |
| 2717 | TSFile | `::/Demo/Asm/MulByHand` | Demo/Asm/MulByHand.HC |
| 2729 | TSFile | `::/Demo/Asm/PutDec` | Demo/Asm/PutDec.HC |
| 2485 | TSFile | `::/Demo/Bitfield` | Demo/Bitfield.HC |
| 2480 | TSFile | `::/Demo/Carry` | Demo/Carry.HC |
| 2674 | TSFile | `::/Demo/ClassMeta` | Demo/ClassMeta.HC |
| 2645 | TSFile | `::/Demo/CompileDemo` | Demo/CompileDemo.HC |
| 2797 | TSFile | `::/Demo/Compiler/RmParTest` | Demo/Compiler/RmParTest.HC |
| 2623 | TSFile | `::/Demo/DateTime` | Demo/DateTime.HC |
| 2483 | TSFile | `::/Demo/Directives` | Demo/Directives.HC |
| 2672 | TSFile | `::/Demo/DolDoc/CallBack` | Demo/DolDoc/CallBack.HC |
| 2589 | TSFile | `::/Demo/DolDoc/CursorMove` | Demo/DolDoc/CursorMove.HC |
| 2670 | TSFile | `::/Demo/DolDoc/Data` | Demo/DolDoc/Data.HC |
| 2668 | TSFile | `::/Demo/DolDoc/DefineStr` | Demo/DolDoc/DefineStr.HC |
| 2587 | TSFile | `::/Demo/DolDoc/TextDemo` | Demo/DolDoc/TextDemo.HC |
| 2585 | TSFile | `::/Demo/DolDoc/TreeDemo` | Demo/DolDoc/TreeDemo.HC |
| 2603 | TSFile | `::/Demo/Dsk/BlkDevRep` | Demo/Dsk/BlkDevRep.HC |
| 2609 | TSFile | `::/Demo/Dsk/SerializeTree` | Demo/Dsk/SerializeTree.HC |
| 2601 | TSFile | `::/Demo/Dsk/UnusedSpaceRep` | Demo/Dsk/UnusedSpaceRep.HC |
| 2615 | TSFile | `::/Demo/ExtChars` | Demo/ExtChars.HC |
| 2734 | TSFile | `::/Demo/FirstSize` | Demo/FirstSize.HC |
| 2662 | TSFile | `::/Demo/GlblVars` | Demo/GlblVars.HC |
| 2477 | TSFile | `::/Demo/Graphics/Balloon` | Demo/Graphics/Balloon.HC |
| 2619 | TSFile | `::/Demo/Graphics/CharAnimation` | Demo/Graphics/CharAnimation.HC |
| 2475 | TSFile | `::/Demo/Graphics/EdSprite` | Demo/Graphics/EdSprite.HC |
| 2617 | TSFile | `::/Demo/Graphics/PanText` | Demo/Graphics/PanText.HC |
| 2467 | TSFile | `::/Demo/Graphics/SpritePut` | Demo/Graphics/SpritePut.HC |
| 2469 | TSFile | `::/Demo/Graphics/SpritePutExt` | Demo/Graphics/SpritePutExt.HC |
| 2473 | TSFile | `::/Demo/Graphics/SpriteRaw` | Demo/Graphics/SpriteRaw.HC |
| 2471 | TSFile | `::/Demo/Graphics/SpriteText` | Demo/Graphics/SpriteText.HC |
| 2329 | TSFile | `::/Demo/Graphics/TinkerOS/GrDir` | Demo/Graphics/TinkerOS/GrDir.HC |
| 2595 | TSFile | `::/Demo/Lectures/MiniGrLib` | Demo/Lectures/MiniGrLib.HC |
| 2629 | TSFile | `::/Demo/MagicPairs` | Demo/MagicPairs.HC |
| 2694 | TSFile | `::/Demo/MemDemo` | Demo/MemDemo.HC |
| 2732 | TSFile | `::/Demo/Memory` | Demo/Memory.HC |
| 2456 | TSFile | `::/Demo/MultiCore/Interrupts` | Demo/MultiCore/Interrupts.HC |
| 2453 | TSFile | `::/Demo/MultiCore/Lock` | Demo/MultiCore/Lock.HC |
| 2451 | TSFile | `::/Demo/MultiCore/MPPrint` | Demo/MultiCore/MPPrint.HC |
| 2446 | TSFile | `::/Demo/MultiCore/MPRadix` | Demo/MultiCore/MPRadix.HC |
| 2444 | TSFile | `::/Demo/MultiCore/Palindrome` | Demo/MultiCore/Palindrome.HC |
| 2441 | TSFile | `::/Demo/MultiCore/Primes` | Demo/MultiCore/Primes.HC |
| 2627 | TSFile | `::/Demo/NullCase` | Demo/NullCase.HC |
| 2666 | TSFile | `::/Demo/ParenWarn` | Demo/ParenWarn.HC |
| 2539 | TSFile | `::/Demo/Print` | Demo/Print.HC |
| 2437 | TSFile | `::/Demo/RadixSort` | Demo/RadixSort.HC |
| 2658 | TSFile | `::/Demo/RegistryDemo` | Demo/RegistryDemo.HC |
| 2691 | TSFile | `::/Demo/StkGrow` | Demo/StkGrow.HC |
| 2581 | TSFile | `::/Demo/SubIntAccess` | Demo/SubIntAccess.HC |
| 2625 | TSFile | `::/Demo/SubSwitch` | Demo/SubSwitch.HC |
| 2465 | TSFileChar | `::/Demo/FancyText` | Demo/FancyText.HC |
| 2365 | TSFileChar | `::/Demo/Games/Cards/CardsDemo` | Demo/Games/Cards/CardsDemo.HC |
| 2641 | TSFileChar | `::/Demo/Games/Collision` | Demo/Games/Collision.HC |
| 2572 | TSFileChar | `::/Demo/Games/Maze` | Demo/Games/Maze.HC |
| 2639 | TSFileChar | `::/Demo/Games/RainDrops` | Demo/Games/RainDrops.HC |
| 2545 | TSFileChar | `::/Demo/Graphics/3DPoly` | Demo/Graphics/3DPoly.HC |
| 2525 | TSFileChar | `::/Demo/Graphics/Blot` | Demo/Graphics/Blot.HC |
| 2501 | TSFileChar | `::/Demo/Graphics/Bounce` | Demo/Graphics/Bounce.HC |
| 2547 | TSFileChar | `::/Demo/Graphics/Box` | Demo/Graphics/Box.HC |
| 2635 | TSFileChar | `::/Demo/Graphics/CommonAncestor` | Demo/Graphics/CommonAncestor.HC |
| 2461 | TSFileChar | `::/Demo/Graphics/Elephant` | Demo/Graphics/Elephant.HC |
| 2489 | TSFileChar | `::/Demo/Graphics/Extents` | Demo/Graphics/Extents.HC |
| 2574 | TSFileChar | `::/Demo/Graphics/FontEd` | Demo/Graphics/FontEd.HC |
| 2631 | TSFileChar | `::/Demo/Graphics/Hanoi` | Demo/Graphics/Hanoi.HC |
| 2499 | TSFileChar | `::/Demo/Graphics/Lines` | Demo/Graphics/Lines.HC |
| 2491 | TSFileChar | `::/Demo/Graphics/NetOfDots` | Demo/Graphics/NetOfDots.HC |
| 2543 | TSFileChar | `::/Demo/Graphics/RotateTank` | Demo/Graphics/RotateTank.HC |
| 2541 | TSFileChar | `::/Demo/Graphics/Shading` | Demo/Graphics/Shading.HC |
| 2551 | TSFileChar | `::/Demo/Graphics/Shadow` | Demo/Graphics/Shadow.HC |
| 2459 | TSFileChar | `::/Demo/Graphics/SpritePlot` | Demo/Graphics/SpritePlot.HC |
| 2463 | TSFileChar | `::/Demo/Graphics/SpritePlot3D` | Demo/Graphics/SpritePlot3D.HC |
| 2493 | TSFileChar | `::/Demo/Graphics/SunMoon` | Demo/Graphics/SunMoon.HC |
| 2553 | TSFileChar | `::/Demo/Graphics/Transform` | Demo/Graphics/Transform.HC |
| 2449 | TSFileChar | `::/Demo/MultiCore/LoadTest` | Demo/MultiCore/LoadTest.HC |
| 2613 | TSFileChar | `::/Demo/ScrnCodes` | Demo/ScrnCodes.HC |
| 2696 | TSFileChar | `::/Demo/Snd/WaterFowl` | Demo/Snd/WaterFowl.HC |
| 2597 | TSFileChar | `::/Demo/TimeIns` | Demo/TimeIns.HC |
| 2688 | TSFileChar | `::/Demo/WordSearch` | Demo/WordSearch.HC |
| 43, 51, 53 | include command | `%s` | generated, dynamic, or unresolved |
| 1446 | include command | `::/Apps/AfterEgypt/Run` | Apps/AfterEgypt/Run.HC |
| 2029 | include command | `::/Apps/BirdsNBoats/Run` | Apps/BirdsNBoats/Run.HC |
| 1993 | include command | `::/Apps/CF2/CF2` | Apps/CF2/CF2.HC |
| 1603 | include command | `::/Apps/Chess/Run` | Apps/Chess/Run.HC |
| 1525 | include command | `::/Apps/Cube/Cube` | Apps/Cube/Cube.HC |
| 365 | include command | `::/Apps/GlowUFOs/GlowUFOs` | Apps/GlowUFOs/GlowUFOs.HC |
| 1813 | include command | `::/Apps/GrModels/Run` | Apps/GrModels/Run.HC |
| 1831 | include command | `::/Apps/KeepAway/Run` | Apps/KeepAway/Run.HC |
| 2134 | include command | `::/Apps/Logic/Run` | Apps/Logic/Run.HC |
| 307 | include command | `::/Apps/Minesweeper/Run` | Apps/Minesweeper/Run.HC |
| 1647 | include command | `::/Apps/Psalmody/Load` | Apps/Psalmody/Load.HC |
| 1624 | include command | `::/Apps/Psalmody/Run` | Apps/Psalmody/Run.HC |
| 353 | include command | `::/Apps/Scorch/Scorch` | Apps/Scorch/Scorch.HC |
| 289 | include command | `::/Apps/Sokoban/Run` | Apps/Sokoban/Run.HC |
| 322 | include command | `::/Apps/Solitaire/Run` | Apps/Solitaire/Run.HC |
| 1660 | include command | `::/Apps/Span/Run` | Apps/Span/Run.HC |
| 1551 | include command | `::/Apps/SpyHunt/Run` | Apps/SpyHunt/Run.HC |
| 1672 | include command | `::/Apps/Strut/Run` | Apps/Strut/Run.HC |
| 275 | include command | `::/Apps/Sudoku/Run` | Apps/Sudoku/Run.HC |
| 339 | include command | `::/Apps/Tetris/Tetris` | Apps/Tetris/Tetris.HC |
| 1583 | include command | `::/Apps/ToTheFront/Run` | Apps/ToTheFront/Run.HC |
| 239 | include command | `::/Apps/Wordle/Run` | Apps/Wordle/Run.HC |
| 1935 | include command | `::/Apps/X-Caliber/Run` | Apps/X-Caliber/Run.HC |
| 2284 | include command | `::/Demo/Asm/AsmAndC1` | Demo/Asm/AsmAndC1.HC |
| 2291 | include command | `::/Demo/Asm/AsmAndC2` | Demo/Asm/AsmAndC2.HC |
| 2275 | include command | `::/Demo/Define` | Demo/Define.HC |
| 2189 | include command | `::/Demo/DolDoc/ClickCallBack` | Demo/DolDoc/ClickCallBack.HC |
| 2264 | include command | `::/Demo/DolDoc/FileRead` | Demo/DolDoc/FileRead.HC |
| 2165 | include command | `::/Demo/DolDoc/Form` | Demo/DolDoc/Form.HC |
| 2204 | include command | `::/Demo/DolDoc/MenuBttn` | Demo/DolDoc/MenuBttn.HC |
| 2225 | include command | `::/Demo/DolDoc/MenuSprite` | Demo/DolDoc/MenuSprite.HC |
| 2157 | include command | `::/Demo/DolDoc/NumBible` | Demo/DolDoc/NumBible.HC |
| 2064 | include command | `::/Demo/Dsk/FPrintF` | Demo/Dsk/FPrintF.HC |
| 2243 | include command | `::/Demo/Exceptions` | Demo/Exceptions.HC |
| 1344 | include command | `::/Demo/Games/BattleLines` | Demo/Games/BattleLines.HC |
| 1359 | include command | `::/Demo/Games/BigGuns` | Demo/Games/BigGuns.HC |
| 1096 | include command | `::/Demo/Games/BlackDiamond` | Demo/Games/BlackDiamond.HC |
| 936 | include command | `::/Demo/Games/BomberGolf` | Demo/Games/BomberGolf.HC |
| 1964 | include command | `::/Demo/Games/CastleFrankenstein` | Demo/Games/CastleFrankenstein.HC |
| 1267 | include command | `::/Demo/Games/CharDemo` | Demo/Games/CharDemo.HC |
| 801 | include command | `::/Demo/Games/Digits` | Demo/Games/Digits.HC |
| 1422 | include command | `::/Demo/Games/DunGen` | Demo/Games/DunGen.HC |
| 887 | include command | `::/Demo/Games/ElephantWalk` | Demo/Games/ElephantWalk.HC |
| 1326 | include command | `::/Demo/Games/FlapBat` | Demo/Games/FlapBat.HC |
| 994 | include command | `::/Demo/Games/FlatTops` | Demo/Games/FlatTops.HC |
| 900 | include command | `::/Demo/Games/Halogen` | Demo/Games/Halogen.HC |
| 1876 | include command | `::/Demo/Games/MassSpring` | Demo/Games/MassSpring.HC |
| 1732 | include command | `::/Demo/Games/RawHide` | Demo/Games/RawHide.HC |
| 1846 | include command | `::/Demo/Games/Rocket` | Demo/Games/Rocket.HC |
| 1862 | include command | `::/Demo/Games/RocketScience` | Demo/Games/RocketScience.HC |
| 1906 | include command | `::/Demo/Games/Squirt` | Demo/Games/Squirt.HC |
| 860 | include command | `::/Demo/Games/Stadium/Stadium` | Demo/Games/Stadium/Stadium.HC |
| 2010 | include command | `::/Demo/Games/Talons` | Demo/Games/Talons.HC |
| 915 | include command | `::/Demo/Games/TheDead` | Demo/Games/TheDead.HC |
| 1034 | include command | `::/Demo/Games/TreeCheckers` | Demo/Games/TreeCheckers.HC |
| 977 | include command | `::/Demo/Games/Varoom` | Demo/Games/Varoom.HC |
| 1008 | include command | `::/Demo/Games/Wenceslas` | Demo/Games/Wenceslas.HC |
| 1755 | include command | `::/Demo/Games/Whap` | Demo/Games/Whap.HC |
| 958 | include command | `::/Demo/Games/ZoneOut` | Demo/Games/ZoneOut.HC |
| 833 | include command | `::/Demo/Graphics/BSpline` | Demo/Graphics/BSpline.HC |
| 1305 | include command | `::/Demo/Graphics/Cartesian` | Demo/Graphics/Cartesian.HC |
| 1083 | include command | `::/Demo/Graphics/Collision` | Demo/Graphics/Collision.HC |
| 751 | include command | `::/Demo/Graphics/Doodle` | Demo/Graphics/Doodle.HC |
| 1768 | include command | `::/Demo/Graphics/Grid` | Demo/Graphics/Grid.HC |
| 1279 | include command | `::/Demo/Graphics/Lattice` | Demo/Graphics/Lattice.HC |
| 123 | include command | `::/Demo/Graphics/Life` | Demo/Graphics/Life.HC |
| 1225 | include command | `::/Demo/Graphics/LightTable` | Demo/Graphics/LightTable.HC |
| 689 | include command | `::/Demo/Graphics/LowPassFilter` | Demo/Graphics/LowPassFilter.HC |
| 706 | include command | `::/Demo/Graphics/MathAudioDemo` | Demo/Graphics/MathAudioDemo.HC |
| 875 | include command | `::/Demo/Graphics/Palette` | Demo/Graphics/Palette.HC |
| 1784 | include command | `::/Demo/Graphics/Pick` | Demo/Graphics/Pick.HC |
| 1798 | include command | `::/Demo/Graphics/Pick3D` | Demo/Graphics/Pick3D.HC |
| 1743 | include command | `::/Demo/Graphics/PoleZeros` | Demo/Graphics/PoleZeros.HC |
| 1255 | include command | `::/Demo/Graphics/PredatorPrey` | Demo/Graphics/PredatorPrey.HC |
| 846 | include command | `::/Demo/Graphics/ScrnCapture` | Demo/Graphics/ScrnCapture.HC |
| 180 | include command | `::/Demo/Graphics/Slider` | Demo/Graphics/Slider.HC |
| 770 | include command | `::/Demo/Graphics/Speedline` | Demo/Graphics/Speedline.HC |
| 816 | include command | `::/Demo/Graphics/Symmetry` | Demo/Graphics/Symmetry.HC |
| 170 | include command | `::/Demo/Graphics/TinkerOS/GPSPAL` | Demo/Graphics/TinkerOS/GPSPAL.HC |
| 140 | include command | `::/Demo/Graphics/TinkerOS/HexPrism` | Demo/Graphics/TinkerOS/HexPrism.HC |
| 1411 | include command | `::/Demo/Graphics/TinkerOS/PalSort` | Demo/Graphics/TinkerOS/PalSort.HC |
| 149 | include command | `::/Demo/Graphics/TinkerOS/Palette` | Demo/Graphics/TinkerOS/Palette.HC |
| 158 | include command | `::/Demo/Graphics/TinkerOS/RandSquares` | Demo/Graphics/TinkerOS/RandSquares.HC |
| 789 | include command | `::/Demo/KeyBitMap` | Demo/KeyBitMap.HC |
| 2077 | include command | `::/Demo/LastClass` | Demo/LastClass.HC |
| 2089 | include command | `::/Demo/Lectures/MiniCompiler` | Demo/Lectures/MiniCompiler.HC |
| 478 | include command | `::/Demo/Math/Pi/PI100` | Demo/Math/Pi/PI100.HC |
| 725 | include command | `::/Demo/MsgLoop` | Demo/MsgLoop.HC |
| 1315 | include command | `::/Demo/MultiCore/MPAdd` | Demo/MultiCore/MPAdd.HC |
| 2046 | include command | `::/Demo/PhoneNumWords` | Demo/PhoneNumWords.HC |
| 2144 | include command | `::/Demo/Prompt` | Demo/Prompt.HC |
| 468 | include command | `::/Demo/RandDemo` | Demo/RandDemo.HC |
| 2111 | include command | `::/Demo/RevFileDemo/Rev` | Demo/RevFileDemo/Rev.HC |
| 736 | include command | `::/Demo/Snd/ASCIIOrgan` | Demo/Snd/ASCIIOrgan.HC |
| 1053 | include command | `::/Demo/Snd/MorseCode` | Demo/Snd/MorseCode.HC |
| 2118 | include command | `::/Demo/SortFileDemo/F64FileGen` | Demo/SortFileDemo/F64FileGen.HC |
| 2119 | include command | `::/Demo/SortFileDemo/F64FileSort` | Demo/SortFileDemo/F64FileSort.HC |
| 2055 | include command | `::/Demo/SuggestSpelling` | Demo/SuggestSpelling.HC |
| 1403 | include command | `::/Demo/TOSTheme` | Demo/TOSTheme.HC |
| 485 | include command | `::/Demo/Tests/CompilerFix` | Demo/Tests/CompilerFix.HC |
| 2125 | include command | `::/Demo/ToHtmlToTXTDemo/HtmlGen` | Demo/ToHtmlToTXTDemo/HtmlGen.HC |
| 2126 | include command | `::/Demo/ToHtmlToTXTDemo/TXTGen` | Demo/ToHtmlToTXTDemo/TXTGen.HC |
| 2099 | include command | `::/Demo/WebLogDemo/WebLogRep` | Demo/WebLogDemo/WebLogRep.HC |

## Unresolved references in reached source

- `Demo/Compiler/RmParTest.HC:18` DirMk: `T:/Tmp`.
- `Demo/Dsk/SerializeTree.HC:9` FilesFind: `/Demo/*.DD*`.
- `Demo/Graphics/TinkerOS/GrDir.HC:1` Cd: `/Misc/Paint/Emojis`.
- `Demo/MultiCore/LoadTest.HC:9` Cd: `::/Compiler`.
- `Apps/Span/SpanNew.HC:70` DirMk: `~/Span`.
- `Apps/Sudoku/Sudoku.HC:99` DirMk: `~/SaveGames`.
- `Apps/Sudoku/Sudoku.HC:109` FileRead: `~/SaveGames/Sudoku.BIN.Z`.
- `Apps/Sudoku/Sudoku.HC:100` FileWrite: `~/SaveGames/Sudoku.BIN.Z`.
- `Apps/ToTheFront/TTFInit.HC:380` FilesFind: `~/ToTheFront/*.HC*`.

## Reachable uncompressed source files

- `Adam/Opt/Gfx/Png.HC`
- `Adam/Opt/Utils/MD5.HC`
- `Apps/AfterEgypt/AfterEgypt.HC`
- `Apps/AfterEgypt/Battle.HC`
- `Apps/AfterEgypt/Camp.HC`
- `Apps/AfterEgypt/Clouds.HC`
- `Apps/AfterEgypt/Comics.HC`
- `Apps/AfterEgypt/GodTalking.HC`
- `Apps/AfterEgypt/HorebA.HC`
- `Apps/AfterEgypt/HorebBMP.HC`
- `Apps/AfterEgypt/HorebBSP.HC`
- `Apps/AfterEgypt/HorebC.HC`
- `Apps/AfterEgypt/Load.HC`
- `Apps/AfterEgypt/Map.HC`
- `Apps/AfterEgypt/Mountain.HC`
- `Apps/AfterEgypt/Quail.HC`
- `Apps/AfterEgypt/Run.HC`
- `Apps/AfterEgypt/WaterRock.HC`
- `Apps/BirdsNBoats/BirdsNBoats.HC`
- `Apps/BirdsNBoats/Run.HC`
- `Apps/CF2/CF2.HC`
- `Apps/Chess/Chess.HC`
- `Apps/Chess/Load.HC`
- `Apps/Chess/Run.HC`
- `Apps/Cube/Cube.HC`
- `Apps/GlowUFOs/GlowUFOs.HC`
- `Apps/GrModels/BallGen.HC`
- `Apps/GrModels/Load.HC`
- `Apps/GrModels/ManGen.HC`
- `Apps/GrModels/Models.HC`
- `Apps/GrModels/Run.HC`
- `Apps/KeepAway/KeepAway.HC`
- `Apps/KeepAway/Load.HC`
- `Apps/KeepAway/Run.HC`
- `Apps/Logic/Load.HC`
- `Apps/Logic/Logic.HC`
- `Apps/Logic/Run.HC`
- `Apps/Minesweeper/Load.HC`
- `Apps/Minesweeper/Minesweeper.HC`
- `Apps/Minesweeper/Run.HC`
- `Apps/Psalmody/JukeBox.HC`
- `Apps/Psalmody/JukePuppet.HC`
- `Apps/Psalmody/Load.HC`
- `Apps/Psalmody/Psalmody.HC`
- `Apps/Psalmody/PsalmodyCtrls.HC`
- `Apps/Psalmody/PsalmodyDraw.HC`
- `Apps/Psalmody/PsalmodyFile.HC`
- `Apps/Psalmody/PsalmodyMain.HC`
- `Apps/Psalmody/Run.HC`
- `Apps/Scorch/Scorch.HC`
- `Apps/Sokoban/Load.HC`
- `Apps/Sokoban/Run.HC`
- `Apps/Sokoban/Sokoban.HC`
- `Apps/Solitaire/Load.HC`
- `Apps/Solitaire/Run.HC`
- `Apps/Solitaire/Solitaire.HC`
- `Apps/Span/Load.HC`
- `Apps/Span/Run.HC`
- `Apps/Span/SpanBridge.HC`
- `Apps/Span/SpanDerive.HC`
- `Apps/Span/SpanMain.HC`
- `Apps/Span/SpanNew.HC`
- `Apps/SpyHunt/Load.HC`
- `Apps/SpyHunt/Run.HC`
- `Apps/SpyHunt/SpyHunt.HC`
- `Apps/Strut/Load.HC`
- `Apps/Strut/Run.HC`
- `Apps/Strut/Strut.HC`
- `Apps/Sudoku/Load.HC`
- `Apps/Sudoku/Run.HC`
- `Apps/Sudoku/Sudoku.HC`
- `Apps/Tetris/Tetris.HC`
- `Apps/ToTheFront/Load.HC`
- `Apps/ToTheFront/Run.HC`
- `Apps/ToTheFront/TTFDraw.HC`
- `Apps/ToTheFront/TTFFire.HC`
- `Apps/ToTheFront/TTFGlbls.HC`
- `Apps/ToTheFront/TTFInit.HC`
- `Apps/ToTheFront/TTFLib.HC`
- `Apps/ToTheFront/TTFMove.HC`
- `Apps/ToTheFront/TTFVis.HC`
- `Apps/ToTheFront/ToTheFront.HC`
- `Apps/Wordle/HolyC.HC`
- `Apps/Wordle/Load.HC`
- `Apps/Wordle/Palette.HC`
- `Apps/Wordle/Run.HC`
- `Apps/Wordle/Wordle.HC`
- `Apps/X-Caliber/Load.HC`
- `Apps/X-Caliber/Run.HC`
- `Apps/X-Caliber/X-Caliber.HC`
- `Apps/X-Caliber/XCCtrls.HC`
- `Demo/Asm/AsmAndC1.HC`
- `Demo/Asm/AsmAndC2.HC`
- `Demo/Asm/AsmAndC3.HC`
- `Demo/Asm/AsmHelloWorld.HC`
- `Demo/Asm/BuzzFizz.HC`
- `Demo/Asm/DivByHand.HC`
- `Demo/Asm/MulByHand.HC`
- `Demo/Asm/PutDec.HC`
- `Demo/Bitfield.HC`
- `Demo/Carry.HC`
- `Demo/ClassMeta.HC`
- `Demo/CompileDemo.HC`
- `Demo/Compiler/RmParTest.HC`
- `Demo/Compiler/RmParens.HC`
- `Demo/DateTime.HC`
- `Demo/Define.HC`
- `Demo/Directives.HC`
- `Demo/DolDoc/CallBack.HC`
- `Demo/DolDoc/ClickCallBack.HC`
- `Demo/DolDoc/CursorMove.HC`
- `Demo/DolDoc/Data.HC`
- `Demo/DolDoc/DefineStr.HC`
- `Demo/DolDoc/FileRead.HC`
- `Demo/DolDoc/Form.HC`
- `Demo/DolDoc/MenuBttn.HC`
- `Demo/DolDoc/MenuSprite.HC`
- `Demo/DolDoc/NumBible.HC`
- `Demo/DolDoc/TextDemo.HC`
- `Demo/DolDoc/TreeDemo.HC`
- `Demo/Dsk/BlkDevRep.HC`
- `Demo/Dsk/FPrintF.HC`
- `Demo/Dsk/SerializeTree.HC`
- `Demo/Dsk/UnusedSpaceRep.HC`
- `Demo/Exceptions.HC`
- `Demo/ExtChars.HC`
- `Demo/FancyText.HC`
- `Demo/FirstSize.HC`
- `Demo/Games/BattleLines.HC`
- `Demo/Games/BigGuns.HC`
- `Demo/Games/BlackDiamond.HC`
- `Demo/Games/BomberGolf.HC`
- `Demo/Games/Cards/Cards.HC`
- `Demo/Games/Cards/CardsDemo.HC`
- `Demo/Games/CastleFrankenstein.HC`
- `Demo/Games/CharDemo.HC`
- `Demo/Games/Collision.HC`
- `Demo/Games/Digits.HC`
- `Demo/Games/DunGen.HC`
- `Demo/Games/ElephantWalk.HC`
- `Demo/Games/FlapBat.HC`
- `Demo/Games/FlatTops.HC`
- `Demo/Games/Halogen.HC`
- `Demo/Games/MassSpring.HC`
- `Demo/Games/Maze.HC`
- `Demo/Games/RainDrops.HC`
- `Demo/Games/RawHide.HC`
- `Demo/Games/Rocket.HC`
- `Demo/Games/RocketScience.HC`
- `Demo/Games/Squirt.HC`
- `Demo/Games/Stadium/Stadium.HC`
- `Demo/Games/Talons.HC`
- `Demo/Games/TheDead.HC`
- `Demo/Games/TreeCheckers.HC`
- `Demo/Games/Varoom.HC`
- `Demo/Games/Wenceslas.HC`
- `Demo/Games/Whap.HC`
- `Demo/Games/ZoneOut.HC`
- `Demo/GlblVars.HC`
- `Demo/Graphics/3DPoly.HC`
- `Demo/Graphics/BSpline.HC`
- `Demo/Graphics/Balloon.HC`
- `Demo/Graphics/Blot.HC`
- `Demo/Graphics/Bounce.HC`
- `Demo/Graphics/Box.HC`
- `Demo/Graphics/Cartesian.HC`
- `Demo/Graphics/CharAnimation.HC`
- `Demo/Graphics/Collision.HC`
- `Demo/Graphics/CommonAncestor.HC`
- `Demo/Graphics/Doodle.HC`
- `Demo/Graphics/EdSprite.HC`
- `Demo/Graphics/Elephant.HC`
- `Demo/Graphics/Extents.HC`
- `Demo/Graphics/FontEd.HC`
- `Demo/Graphics/Grid.HC`
- `Demo/Graphics/Hanoi.HC`
- `Demo/Graphics/Lattice.HC`
- `Demo/Graphics/Life.HC`
- `Demo/Graphics/LightTable.HC`
- `Demo/Graphics/Lines.HC`
- `Demo/Graphics/LowPassFilter.HC`
- `Demo/Graphics/MathAudioDemo.HC`
- `Demo/Graphics/NetOfDots.HC`
- `Demo/Graphics/Palette.HC`
- `Demo/Graphics/PanText.HC`
- `Demo/Graphics/Pick.HC`
- `Demo/Graphics/Pick3D.HC`
- `Demo/Graphics/PoleZeros.HC`
- `Demo/Graphics/PredatorPrey.HC`
- `Demo/Graphics/RotateTank.HC`
- `Demo/Graphics/ScrnCapture.HC`
- `Demo/Graphics/Shading.HC`
- `Demo/Graphics/Shadow.HC`
- `Demo/Graphics/Slider.HC`
- `Demo/Graphics/Speedline.HC`
- `Demo/Graphics/SpritePlot.HC`
- `Demo/Graphics/SpritePlot3D.HC`
- `Demo/Graphics/SpritePut.HC`
- `Demo/Graphics/SpritePutExt.HC`
- `Demo/Graphics/SpriteRaw.HC`
- `Demo/Graphics/SpriteText.HC`
- `Demo/Graphics/SunMoon.HC`
- `Demo/Graphics/Symmetry.HC`
- `Demo/Graphics/TinkerOS/GPSPAL.HC`
- `Demo/Graphics/TinkerOS/GrDir.HC`
- `Demo/Graphics/TinkerOS/HexPrism.HC`
- `Demo/Graphics/TinkerOS/PalSort.HC`
- `Demo/Graphics/TinkerOS/Palette.HC`
- `Demo/Graphics/TinkerOS/RandSquares.HC`
- `Demo/Graphics/Transform.HC`
- `Demo/KeyBitMap.HC`
- `Demo/LastClass.HC`
- `Demo/Lectures/MiniCompiler.HC`
- `Demo/Lectures/MiniGrLib.HC`
- `Demo/MagicPairs.HC`
- `Demo/Math/Pi/BnPiKernel.HC`
- `Demo/Math/Pi/PI100.HC`
- `Demo/MemDemo.HC`
- `Demo/Memory.HC`
- `Demo/MsgLoop.HC`
- `Demo/MultiCore/Interrupts.HC`
- `Demo/MultiCore/LoadTest.HC`
- `Demo/MultiCore/Lock.HC`
- `Demo/MultiCore/MPAdd.HC`
- `Demo/MultiCore/MPPrint.HC`
- `Demo/MultiCore/MPRadix.HC`
- `Demo/MultiCore/Palindrome.HC`
- `Demo/MultiCore/Primes.HC`
- `Demo/NullCase.HC`
- `Demo/ParenWarn.HC`
- `Demo/PhoneNumWords.HC`
- `Demo/Print.HC`
- `Demo/Prompt.HC`
- `Demo/RadixSort.HC`
- `Demo/RandDemo.HC`
- `Demo/RegistryDemo.HC`
- `Demo/RevFileDemo/Rev.HC`
- `Demo/ScreenSavers/Default.HC`
- `Demo/ScreenSavers/LineSand.HC`
- `Demo/ScreenSavers/NewGlass.HC`
- `Demo/ScreenSavers/ShadowDance.HC`
- `Demo/ScreenSavers/TDance.HC`
- `Demo/ScreenSavers/Toast.HC`
- `Demo/ScrnCodes.HC`
- `Demo/Snd/ASCIIOrgan.HC`
- `Demo/Snd/MorseCode.HC`
- `Demo/Snd/WaterFowl.HC`
- `Demo/SortFileDemo/F64FileGen.HC`
- `Demo/SortFileDemo/F64FileSort.HC`
- `Demo/StkGrow.HC`
- `Demo/SubIntAccess.HC`
- `Demo/SubSwitch.HC`
- `Demo/SuggestSpelling.HC`
- `Demo/TOSTheme.HC`
- `Demo/Tests/CompilerFix.HC`
- `Demo/TimeIns.HC`
- `Demo/ToHtmlToTXTDemo/HtmlGen.HC`
- `Demo/ToHtmlToTXTDemo/TXTGen.HC`
- `Demo/ToHtmlToTXTDemo/ToHtml.HC`
- `Demo/ToHtmlToTXTDemo/ToTXT.HC`
- `Demo/WebLogDemo/WebLogRep.HC`
- `Demo/WordSearch.HC`
