#!/usr/bin/env python3
"""Verify the Java host I/O against actual HolyC code emitted to the JVM."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[2]
HOST='aiwnios/runtime/GuestHostIO'
TESTS={
    'VFsExists':('exists','(J)J'),
    'CmdLineGetStr':('cmdLineGetStr','(J)J'),
    'VFsIsDir':('isDir','(J)J'),
    'VFsFSize':('fileSize','(J)J'),
    'VFsFRead':('read','(JJ)J@2'),
    'VFsFWrite':('write','(JJJ)J'),
    'PutS':('putS','(J)V@1'),
    'Free':('free','(J)V'),
    '__GetTicksHP':('ticksMicros','()J'),
    '__GetTicks':('ticksMillis','()J'),
    'UnixNow':('unixNow','()J'),
}


def run(*cmd,**kwargs):
    return subprocess.run(cmd,check=True,timeout=60,**kwargs)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('compiler',type=Path)
    p.add_argument('boot',type=Path)
    p.add_argument('--jdk',type=Path,required=True)
    a=p.parse_args()
    j=a.jdk.resolve(strict=True)
    air=ROOT/'vendor/air/runtime/java/air/runtime'
    env={k:v for k,v in os.environ.items() if not k.startswith('AIWN_')}
    env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',AIWN_BLOCK_BACKEND='1',AIWN_BLOCK_STRICT='1')
    with tempfile.TemporaryDirectory(prefix='aiwnios-jvm-host-io-') as tmp:
        tmp=Path(tmp)
        imports=[arg for name,(method,signature) in TESTS.items()
                 for arg in ('--import',f'{name}={HOST if name!="Free" else "aiwnios/runtime/HostIoOracle"}.{method}:{signature}')]
        run(sys.executable,ROOT/'ports/jvm/tools/holyc-to-jvm.py','--module','--unsafe',*imports,
            a.compiler.resolve(strict=True),a.boot.resolve(strict=True),HERE/'HostIo.HC',
            'HostIoRoundTrip,HostIoFrame,HostIoTerminal',tmp/'HostIoGuest.class',env=env)
        host=ROOT/'ports/jvm/runtime/aiwnios/runtime'
        run(j/'bin/javac','--release','22','-cp',tmp,'-d',tmp,
            host/'DataHeap.java',host/'GuestHostIO.java',air/'TaskContext.java',air/'StaticData.java',
            air/'ModuleBlobs.java',air/'NativeMemory.java',HERE/'HostIoOracle.java')
        data=tmp/'data'
        data.mkdir()
        run(j/'bin/java','-Xverify:all','--illegal-native-access=deny','-cp',tmp,
            'aiwnios.runtime.HostIoOracle',data,env={'PATH':'','LC_ALL':'C'},cwd=data)

        run(j/'bin/javac','--release','22','-cp',tmp,'-d',tmp,
            ROOT/'vendor/air/runtime/java22/air/runtime/NativeCalls.java',host/'ProgramLinker.java',
            host/'GuestDisplay.java',host/'GuestEnvironment.java',HERE/'GuestEnvironmentOracle.java')
        combined=tmp/'combined'
        combined.mkdir()
        run(j/'bin/java','-Djava.awt.headless=true','-Xverify:all','--illegal-native-access=deny',
            '-cp',tmp,'aiwnios.runtime.GuestEnvironmentOracle',combined,env={'PATH':'','LC_ALL':'C'},cwd=combined)

        exporter=(sys.executable,ROOT/'ports/jvm/tools/holyc-to-jvm.py','--module','--unsafe')
        native=(a.compiler.resolve(strict=True),a.boot.resolve(strict=True))
        run(*exporter,*native,ROOT/'ports/jvm/runtime/boot/DiskLayout.HC','DiskLayout',tmp/'HcrtDiskLayout.class',env=env)
        disk_imports={
            'BlkDevsInitAll':'HcrtDisk.blkDevsInitAll:()V',
            'DskChg':'HcrtDisk.dskChg:(J)V',
            'HomeSet':'HcrtDisk.homeSet:(J)V',
            'Cd':'HcrtDisk.cd:(JJ)J',
            'VFsExists':'GuestHostIO.exists:(J)J',
        }
        disk_args=[arg for name,target in disk_imports.items()
                   for arg in ('--import',f'{name}=aiwnios/runtime/{target}')]
        run(*exporter,*disk_args,*native,HERE/'BootDisk.HC',
            'BootDisk,BootDiskWalk',tmp/'BootDiskGuest.class',env=env)
        run(j/'bin/javac','--release','22','-cp',tmp,'-d',tmp,
            host/'HcrtDisk.java',HERE/'BootDiskOracle.java')
        disk=tmp/'disk'
        disk.mkdir()
        run(j/'bin/java','-Djava.awt.headless=true','-Xverify:all','--illegal-native-access=deny',
            '-cp',tmp,'aiwnios.runtime.BootDiskOracle',disk,env={'PATH':'','LC_ALL':'C'},cwd=disk)


if __name__=='__main__':
    main()
