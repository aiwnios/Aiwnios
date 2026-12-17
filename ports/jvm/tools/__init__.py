"""Build the Aiwnios JVM boot image from the native seed and runtime sources."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
BOOT = ROOT / "ports/jvm/runtime/boot"
NATIVE = ROOT / "ports/jvm/tools/native"
