import plistlib
import sys

with open(sys.argv[1], "rb") as stream:
    baseline = plistlib.load(stream)
with open(sys.argv[2], "rb") as stream:
    experiment = plistlib.load(stream)
entries = experiment["Kernel"]["Add"]
matches = [i for i, entry in enumerate(entries) if entry["BundlePath"] == "IntelRSTRemapProbe.kext"]
if matches != [len(entries) - 1]:
    raise SystemExit("Probe must be the single last added kext")
added = entries.pop()
expected = {
    "Arch": "x86_64", "BundlePath": "IntelRSTRemapProbe.kext",
    "Comment": "Read-only RST remap probe; does not expose a disk",
    "Enabled": True, "ExecutablePath": "Contents/MacOS/IntelRSTRemapProbe",
    "MaxKernel": "23.99.99", "MinKernel": "23.0.0", "PlistPath": "Contents/Info.plist"
}
if added != expected:
    raise SystemExit("Unexpected probe injection fields")
if experiment != baseline:
    raise SystemExit("Unrelated OpenCore configuration change detected")
print("PASS: only one read-only probe added; all existing OpenCore settings unchanged")
