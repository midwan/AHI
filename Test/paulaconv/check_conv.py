"""Check paulaconv captures against the reference Paula conversion.

Reference (the original paula.audio code): each 8-bit Paula stream holds the
most significant byte of every sample of one channel; a 14-bit mode adds a
low stream holding the next byte shifted right by two.

usage: check_conv.py CAPTURE [CAPTURE...]
       check_conv.py --same A B   (byte-identical captures from two builds)
"""
import struct
import sys

AHIST_M16S, AHIST_S16S, AHIST_M32S, AHIST_S32S = 1, 3, 8, 10
FOURTEEN = {0x20001, 0x20002, 0x20003, 0x20004, 0x20005, 0x20006,
            0x2000D, 0x2000E, 0x2000F, 0x20020, 0x20021}


def load(path):
    data = open(path, "rb").read()
    magic, mode, btype, frames, mixlen, ticks = struct.unpack(">6L", data[:24])
    lens = struct.unpack(">4L", data[24:40])
    if magic != 0x50434E56:
        raise SystemExit(f"{path}: bad magic")
    pos = 40
    mix = data[pos:pos + mixlen]
    pos += mixlen
    streams = []
    for n in lens:
        streams.append(data[pos:pos + n])
        pos += n
    if pos != len(data):
        raise SystemExit(f"{path}: trailing data")
    return mode, btype, frames, mix, streams, ticks


def expected(mode, btype, frames, mix):
    fsize, chans, ssize = {AHIST_M16S: (2, 1, 2), AHIST_S16S: (4, 2, 2),
                           AHIST_M32S: (4, 1, 4), AHIST_S32S: (8, 2, 4)}[btype]
    if len(mix) < frames * fsize:
        raise SystemExit("mix log shorter than output")
    out = {}
    for c in range(chans):
        base = c * ssize
        out[f"ch{c}hi"] = bytes(mix[f * fsize + base] for f in range(frames))
        if mode in FOURTEEN:
            out[f"ch{c}lo"] = bytes(mix[f * fsize + base + 1] >> 2
                                    for f in range(frames))
    return out


CALIBRATED = {0x2000D, 0x2000E, 0x2000F}


def check(path):
    mode, btype, frames, mix, streams, ticks = load(path)
    if mode in CALIBRATED:
        print(f"SKIP {path}: mode 0x{mode:X} runs the calibrated routines, "
              f"which have no reference here; compare builds with --same "
              f"(conversion {ticks} EClock ticks, {ticks / frames:.4f}/frame)")
        return True
    exp = expected(mode, btype, frames, mix)
    got = [s for s in streams if s]
    unmatched = dict(exp)
    for i, s in enumerate(got):
        if len(s) != frames:
            print(f"FAIL {path}: stream {i} has {len(s)} bytes, want {frames}")
            return False
        name = next((k for k, v in unmatched.items() if v == s), None)
        if name is None:
            ref = list(exp.values())
            diffs = min(sum(a != b for a, b in zip(s, r)) for r in ref)
            print(f"FAIL {path}: stream {i} matches no reference stream "
                  f"({diffs} bytes differ from the closest)")
            return False
        del unmatched[name]
    if unmatched:
        print(f"FAIL {path}: missing streams {sorted(unmatched)}")
        return False
    print(f"PASS {path}: mode 0x{mode:X}, buffer type {btype}, {frames} frames, "
          f"{len(got)} streams, conversion {ticks} EClock ticks "
          f"({ticks / frames:.4f}/frame)")
    return True


def main(argv):
    if argv[:1] == ["--same"]:
        a, b = open(argv[1], "rb").read(), open(argv[2], "rb").read()
        # The tick count (bytes 20-23) differs by design.
        same = a[:20] == b[:20] and a[24:] == b[24:]
        print(("SAME " if same else "DIFFER ") + f"{argv[1]} {argv[2]}")
        return 0 if same else 1
    ok = all([check(p) for p in argv])
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
