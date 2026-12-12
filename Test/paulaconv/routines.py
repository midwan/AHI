"""Name the conversion routine each paulaconv run executed.

usage: routines.py LISTING RESULTDIR
The listing is vasm's -L output for the driver build under test. Addresses
are anchored on the 0x2000B run, which must be SoftInt_8bitM.
"""
import glob, os, re, sys

syms = {}
for line in open(sys.argv[1], encoding="latin-1"):
    m = re.match(r"^(SoftInt_\w+)\s+\w+:([0-9A-F]+)\s*$", line)
    if m:
        syms[m.group(1)] = int(m.group(2), 16)
runs = {}
for txt in glob.glob(os.path.join(sys.argv[2], "0x*.txt")):
    m = re.search(r"mode (0x\w+) .* softint (0x\w+)", open(txt).read())
    runs[int(m.group(1), 16)] = int(m.group(2), 16)
base = runs[0x2000B] - syms["SoftInt_8bitM"]
for mode in sorted(runs):
    names = [k for k, v in syms.items() if v + base == runs[mode]]
    print(f"0x{mode:X} {names[0] if names else '?'}")
