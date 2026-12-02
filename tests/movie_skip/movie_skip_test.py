"""Movie skip vs. field scripts that wait for a movie frame (GitHub #107).

Runs the real frame-wait loop of the Shinra 2F store TV (field blin2_i, entity "TV",
script 4: MVIEF / IFSW frame < N / JMPB, ending at "frame < 980") against three
models of the frame word the engine copies from get_movie_frame() every field frame:

  played    the movie plays to the end: frames count up, then 0 once it stops
  old skip  Start skips at frame 300: the movie stops, get_movie_frame() is 0 from then on
  new skip  Start skips at frame 300: get_movie_frame() reports the movie's last frame
            for 30 polls (tools/ffnx_edit_android.py, ff7r_movie_skipped), then 0

The script must get past its last wait in "played" and "new skip"; "old skip" is the
soft-lock the issue reports. Needs the game's field/flevel.lgp (game/data, not in git):
  py -I tests/movie_skip/movie_skip_test.py [path/to/flevel.lgp]
"""
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LGP = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'game', 'data', 'field', 'flevel.lgp')

MOVIE_FRAMES = 1100      # any length past the script's last wait (980)
SKIP_AT = 300
SKIP_POLLS = 30          # ff7r_movie_skipped(): polls that read a skipped movie as ended


def lgp_file(path, want):
    with open(path, 'rb') as f:
        f.seek(12)
        n = struct.unpack('<I', f.read(4))[0]
        for _ in range(n):
            e = f.read(27)
            if e[:20].split(b'\0')[0].decode() == want:
                f.seek(struct.unpack('<I', e[20:24])[0] + 20)
                size = struct.unpack('<I', f.read(4))[0]
                return f.read(size)
    raise SystemExit(f'{want} not in {path}')


def lzss(d):
    out = bytearray()
    i = 0
    while i < len(d):
        flags = d[i]
        i += 1
        for b in range(8):
            if i >= len(d):
                break
            if flags & (1 << b):
                out.append(d[i])
                i += 1
            else:
                off = d[i] | ((d[i + 1] & 0xF0) << 4)
                ln = (d[i + 1] & 0x0F) + 3
                i += 2
                start = len(out) - ((len(out) - 18 - off) & 0xFFF)
                for k in range(ln):
                    out.append(out[start + k] if start + k >= 0 else 0)
    return out


def tv_script():
    u = lzss(lgp_file(LGP, 'blin2_i')[4:])
    s0, s1 = struct.unpack('<II', u[6:14])
    scr = u[s0 + 4:s1]
    ne, nakao = scr[2], struct.unpack('<H', scr[6:8])[0]
    names = [scr[32 + 8 * k:40 + 8 * k].split(b'\0')[0].decode() for k in range(ne)]
    base = 32 + 8 * ne + 4 * nakao
    e = names.index('TV')
    start, end = (struct.unpack('<H', scr[base + 64 * e + 2 * s:base + 64 * e + 2 * s + 2])[0] for s in (4, 5))
    return scr, start, end


def run(scr, start, end, frame_source, max_frames=20000):
    """Run the TV script's frame-wait part; one field frame per backward jump.
    Returns the field frame at which it passed its last frame wait, or None."""
    pc = scr.index(b'\xfa', start)      # first MVIEF: the waits start here
    var = {}
    waits = []
    frame = 0
    word = frame_source(frame)
    while frame < max_frames:
        op = scr[pc]
        if op == 0xFA:                   # MVIEF banks var: var = movie frame
            var[scr[pc + 2]] = word
            pc += 3
        elif op == 0x16:                 # IFSW banks a(2) b(2) cmp jump
            a, b = struct.unpack('<HH', scr[pc + 2:pc + 6])
            cmp, jump = scr[pc + 6], scr[pc + 7]
            assert cmp == 3, 'only "frame < N" waits expected'
            if var[a & 0xFF] < b:
                pc += 8
            else:
                waits.append((b, frame))
                pc += 7 + jump
        elif op == 0x12:                 # JMPB: loop back, next field frame
            pc -= scr[pc + 1]
            frame += 1
            word = frame_source(frame)
        elif op == 0xF0:                 # MUSIC
            pc += 2
        else:                            # past the waits
            return waits
        if pc >= end:
            return waits
    return None


def main():
    scr, start, end = tv_script()

    def played(f):
        return f if f <= MOVIE_FRAMES else 0

    def old_skip(f):
        return f if f <= SKIP_AT else 0

    def new_skip(f):
        if f <= SKIP_AT:
            return f
        return MOVIE_FRAMES if f <= SKIP_AT + SKIP_POLLS else 0

    results = {name: run(scr, start, end, fn) for name, fn in
               (('played', played), ('old skip', old_skip), ('new skip', new_skip))}
    for name, waits in results.items():
        print(f'{name:9}: ' + ('STUCK (soft-lock)' if waits is None else
                               ', '.join(f'frame>={n} passed at field frame {f}' for n, f in waits)))
    ok = results['played'] is not None and results['old skip'] is None and results['new skip'] is not None
    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
