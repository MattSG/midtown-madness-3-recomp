"""Look for missing walls and ground all over a city.

Samples four headings from reachable block centres. Checks wall allocation
refusals and nearby ground residency after settling. Reports rejected placements
as skipped, since the teleport requires usable collision at the destination.

  py tools/game_test/wall_sweep.py --exe build/RelWithDebInfo/mm3_recomp.exe --game game_files --save <template>
      [--city paris|washington] [--part 0/2] [KEY=VALUE env ...]
"""
import argparse
import math
import re
import struct
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.game_test.run import Session

LINE = re.compile(r'\[MM3_WALLS\] city (\w+).*')
TABLE = re.compile(r'([a-z][a-z ]*?) (\d+)/(\d+)(?: \((\d+) refused\))?')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--exe', required=True)
    ap.add_argument('--game', required=True)
    ap.add_argument('--save', required=True)
    ap.add_argument('--city', default='paris', choices=('paris', 'washington'))
    ap.add_argument('--part', default='0/1')
    ap.add_argument('--settle', type=float, default=1.2)
    ap.add_argument('--capture', action='store_true', help='Save a frame for each sampled heading')
    ap.add_argument('--point', nargs=2, type=float, metavar=('X', 'Z'), action='append')
    a, extra = ap.parse_known_args()
    part, parts = map(int, a.part.split('/'))
    if not 0 <= part < parts or not 1.1 <= a.settle <= 10:
        ap.error('part must be zero-based and settle must be between 1.1 and 10 seconds')
    env = dict(MM3_WALL_TRACE='1', MM3_NO_DIALOGS='1', RECOMP_FPS_LIMIT='60', RECOMP_WINDOW_SIZE='640x360',
               MM3_MOD_DRAW_DISTANCE='1', MM3_MOD_FRAMERATE='1', MM3_MOD_WIDESCREEN='1')
    env.update(x.split('=', 1) for x in extra)
    peak, refused, unloaded, skipped, n = {}, [], [], 0, 0
    with Session(a.exe, a.game, save_template=a.save, timeout=1800, env=env) as g, (g.run_dir / 'stderr.log').open(
            encoding='utf8', errors='replace') as log:
        print(g.run_dir, flush=True)
        g.run({'steps': [{'action': 'wait_log', 'text': '[MOD] skip_intro: intro', 'timeout': 60}, {'action': 'wait', 'seconds': 9}]})
        for button, after in [('start', 3), ('a', 7), ('down', 2), ('a', 3), ('a', 2)] + \
                [('right', 2)] * (a.city == 'washington') + [('a', 2)] * 4:
            g.press(button)
            g.wait(after)
        g.wait_player(timeout=60, advance='start')
        g.wait(2)

        def word(address, kind='<I'):
            return struct.unpack(kind, bytes.fromhex(g.request(f'peek {address:x} 4')))[0]

        def tables(where):
            for line in log:
                m = LINE.search(line)
                if not m:
                    continue
                for name, used, room, lost in TABLE.findall(line.split('passes:')[1]):
                    if name not in peak or int(used) > peak[name][0]:
                        peak[name] = (int(used), int(room), where)
                    if int(lost or 0):
                        refused.append((where, name, int(lost)))
                yield int(m[1], 16)
        reports = list(tables('start'))
        if not reports or not reports[-1]:
            raise RuntimeError('No city wall telemetry after entering Cruise')
        city = reports[-1]
        nx, nz = word(city + 0x15010), word(city + 0x15014)
        x0, z0, size = (word(city + o, '<f') for o in (0x15034, 0x1503C, 0x1505C))
        grid = word(city + 0x15304)
        blocks = [(x if z % 2 == 0 else nx - 1 - x, z) for z in range(nz) for x in range(nx)]
        blocks = blocks[len(blocks) * part // parts:len(blocks) * (part + 1) // parts]
        points = a.point or [(round(x0 + (x + .5) * size), round(z0 + (z + .5) * size)) for x, z in blocks]
        print(f'{a.city} {nx}x{nz} blocks of {size:.0f} m, {len(points)} positions to visit', flush=True)
        for px, pz in points:
            x = math.floor((px - x0) / size)
            z = math.floor((pz - z0) / size)
            for look in range(4):
                where = (px, pz, look * 90)
                reply = g.query('teleport %g %g %g' % (where[0], where[1], look * math.pi / 2), 3)
                if reply.get('result') == 'no usable ground at destination':
                    skipped += 1
                    if a.point:
                        raise AssertionError(f'Required point has no usable ground: {where}')
                    break
                if reply.get('result') != 'applied' or math.hypot(reply['x'] - px, reply['z'] - pz) > 2:
                    raise AssertionError(f'Teleport did not reach {where}: {reply}')
                g.wait(a.settle)
                if city not in list(tables(where)):
                    raise AssertionError(f'No wall pass at {where}')
                if a.capture:
                    g.emit('wall_capture', position=where, **g.capture())
                n += 1
            else:
                for bz in range(max(z - 1, 0), min(z + 2, nz)):
                    for bx in range(max(x - 1, 0), min(x + 2, nx)):
                        if not word(grid + 4 * (bz * nx + bx)):
                            unloaded.append((x, z, bx, bz))
        g.result['wall_sweep'] = dict(views=n, skipped=skipped, peak=peak, refused=refused, unloaded=unloaded)
        if not n or refused or unloaded:
            raise AssertionError(f'{n} views, {sum(row[2] for row in refused)} wall refusals and '
                                 f'{len(unloaded)} unloaded nearby blocks')
    print(f'{n} views, {skipped} blocks without ground')
    for name, (used, room, where) in peak.items():
        print(f'  {name:15} {used}/{room} at {where}')


if __name__ == '__main__':
    sys.exit(main())
