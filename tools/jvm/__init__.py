"""Build the Aiwnios JVM boot image from the native seed and runtime sources."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BOOT = ROOT / "runtime/jvm/boot"
NATIVE = ROOT / "tools/jvm/native"
