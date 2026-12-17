#!/usr/bin/env python3
"""Package and verify the live multi-function HolyC compiler CLI."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def package(jdk, runtime, cli, out):
    if out.exists():
        raise FileExistsError(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='aiwn-jvm-cli-',dir=out.parent) as tmp:
        tmp=Path(tmp)
        classes=tmp/'cli'
        classes.mkdir()
        subprocess.run([jdk/'bin/javac','--release','24','-cp',runtime,'-d',classes,cli],check=True)
        jar=tmp/'AiwniosJvmCompiler.jar'
        roots=('HolyCLex.class','HolyCLoop.class','air','aiwnios','expression-argc.bin','lex-tables')
        archive=[item for name in roots for item in ('-C',runtime,name)]
        subprocess.run([jdk/'bin/jar','--create','--file',jar,'--main-class','aiwnios.runtime.HolyCJvmCli',
                        *archive,'-C',classes,'aiwnios'],check=True)
        source=tmp/'Weighted.HC'
        source.write_text('''
I64 Weighted(I64 x,I64 y) {
    I64 sum=0;
    while(y>0) {sum=sum+x; y=y-1;}
    return sum;
}
I64 Entry(I64 a,I64 b,I64 c) {return Weighted(a,b)+Weighted(b,c);}
F64 Mixed(I64 a,F64 b) {return (a+b)/2.0;}
''')
        args=[jdk/'bin/java','-Xverify:all','--illegal-native-access=deny','-jar',jar]
        isolation={'cwd':tmp,'env':{'PATH':'','LC_ALL':'C'},'capture_output':True,'text':True,'timeout':30}
        for cmd,expected in [
            (['--list',source],'Weighted/2\nEntry/3\nMixed/2\n'),
            (['--run',source,'Entry','7','5','3'],'50\n'),
            (['--run',source,'Weighted','-9','7'],'-63\n'),
            (['--run',source,'Mixed','7','2.5'],'4.75\n'),
        ]:
            result=subprocess.run([*args,*cmd],check=True,**isolation)
            if result.stdout!=expected:
                raise ValueError(f'JAR result mismatch: {result.stdout!r} != {expected!r}')
        invalid=subprocess.run([*args,'--run',source,'Entry','5'],**isolation)
        if invalid.returncode!=2 or 'expects 3 arguments' not in invalid.stderr:
            raise ValueError('JAR did not reject invalid function arity')
        os.link(jar,out)
    print(f'Verified standalone module compiler JAR: {out}')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--jdk',type=Path,required=True)
    p.add_argument('--runtime',type=Path,required=True,help='verified multi-function loop/probe.py output')
    p.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    package(a.jdk.resolve(strict=True),a.runtime.resolve(strict=True),
            Path(__file__).resolve().parents[3] / 'ports/jvm/runtime/boot/loop/HolyCJvmCli.java',a.output.resolve())
