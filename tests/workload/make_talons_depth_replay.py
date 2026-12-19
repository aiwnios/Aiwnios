"""Generate a repeatable CPU-frame workload without editing the shipping game."""
import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    # The stock HolyC file contains embedded binary sprite definitions.
    source = (here.parents[1] / "Demo/Games/Talons.HC").read_bytes()
    edits = {
        b"I64 update_jiffy_limit;": b"I64 update_jiffy_limit,bench_frame;",
        b"update=winmgr.updates&65535": b"update=bench_frame",
        b"update_jiffy_limit=cnts.jiffies+JIFFY_FREQ/40;": b"update_jiffy_limit=I64_MAX;",
        b"Tri(tS,0.2)": b"Tri(0.1,0.2)",
        b"tt<5.0 && Blink": b"FALSE",
        b"tt=tS-game_t0;": b"tt=1.0;",
        b"8*(1.1-Gs->idle_factor)": b"8.8",
        b'  for (i=0;i<mp_cnt;i++)\n    Spawn(&MPDoPanels,Fs,"Do Panels",i);':
            b"  MPDoPanels(Fs);",
        b"\nTalons;\n": b"\n" + (here / "talons_depth_frames.HC").read_bytes() + b"\n",
    }
    for old, new in edits.items():
        if source.count(old) != 1:
            raise SystemExit(f"stock Talons changed at {old!r}; do not time this replay")
        source = source.replace(old, new)
    args.output.write_bytes(source)


if __name__ == "__main__":
    main()
