"""A linked race with many players on one PC: one real host, a few real joiners, the rest stand-ins.

Usage: python tools/game_test/many_players.py --exe EXE --game-dir DIR --save-template TPL [--standins 30] [--joiners 1]

The host makes the stand-ins itself (MM3_TEST_PLAYERS, src/mm3_players.c): real player objects and cars, with
no console behind them. That covers the player tables, start places, race scripts, frame rate and the traffic a
joiner receives. It does not cover many consoles joining or voice. The host's upload in a full race is worked
out from the joiners' traffic: every console sends its car to every other through the host. --joiners 7 --standins 0 is an
all-real race, at about one CPU core and 450 MB of video memory each.
Exit 0 when every copy survived, all cars exist, and joiners see them where the host does.
"""
import argparse, json, math, os, select, socket, sys, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))
from tools.game_test.run import Session

PORT = 3075
MODES = ("cruise", "checkpoint", "gold", "tag", "hunter", "stayaway")   # as Host Setup lists them
QUIET = {"RECOMP_APU_DSP": "0", "RECOMP_NET": "nat", "MM3_LIVE_TRACE": "1"}
FULL_RACE = 64


class Meter(threading.Thread):
    """Passes one joiner's datagrams to the relay and back, counting them."""
    def __init__(self, relay_port):
        super().__init__(daemon=True)
        self.near, self.far = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(2))
        for s in (self.near, self.far):
            s.bind(("127.0.0.1", 0))
        self.port, self.relay, self.joiner = self.near.getsockname()[1], ("127.0.0.1", relay_port), None
        self.down = self.up = self.packets = 0
        self.running = True

    def run(self):
        while self.running:
            for s in select.select([self.near, self.far], [], [], .2)[0]:
                try:
                    data, sender = s.recvfrom(2048)
                except ConnectionResetError:        # Windows: the other end is not up yet
                    continue
                if s is self.near:
                    self.joiner = sender
                    self.up += len(data)
                    self.far.sendto(data, self.relay)
                elif self.joiner:
                    self.down += len(data)
                    self.packets += 1
                    self.near.sendto(data, self.joiner)
        self.near.close()
        self.far.close()

    def counts(self):
        return self.down, self.up, self.packets, time.monotonic()


def rates(before, after):
    seconds = after[3] - before[3]
    return {name: round((after[i] - before[i]) / seconds / scale, 1)
            for i, (name, scale) in enumerate((("down_kB_s", 1000), ("up_kB_s", 1000), ("down_packets_s", 1)))}


def upload(down, joiners, players):
    """Mbit/s the host sends when all players are real. Every console sends its car to every
    other, all through the host, so each joiner hears players - 1 of them."""
    return round((players - 1) ** 2 * down / joiners * 8 / 1000, 1)


def apart(host, joiner, tolerance=20):
    """{player number: metres} for the host's cars that the joiner has elsewhere, or None for not at all.
    A moving car is a few metres behind on the other copy."""
    there, lost = {c["number"]: c for c in joiner}, {}
    for car in host:
        other = there.get(car["number"])
        far = other and math.hypot(other["x"] - car["x"], other["z"] - car["z"])
        if other is None or far > tolerance:
            lost[car["number"]] = other and round(far)
    return lost


def timing(session):
    """(host seconds, game updates, seconds of game time dropped, frames shown) at the last flush."""
    rows = [r.split(",") for r in (session.run_dir / "ticks.csv").read_text().splitlines()]
    r = next(r for r in reversed(rows[1:]) if len(r) == len(rows[0]))  # the last line may be half written
    return float(r[0]), int(r[1]), float(r[6]), int(r[9])


def pace(before, after):
    """30 updates a second is full speed; fewer, or dropped time, is a game that cannot keep up."""
    s, updates, dropped, shown = (b - a for a, b in zip(before, after))
    return {"updates_s": round(updates / s, 1), "dropped_s": round(dropped, 2), "fps": round(shown / s, 1)}


class Race:
    def __init__(self, args):
        self.args, self.copies, self.errors = args, {}, []
        self.hosted, self.go, self.over = (threading.Event() for _ in range(3))
        self.boot, self.joined = threading.Semaphore(2), threading.Semaphore(0)
        self.driving = threading.Semaphore(0)
        self.meters = [Meter(args.port) for _ in range(args.joiners)]

    def copy(self, i):
        a = self.args
        env = dict(QUIET, MM3_TIMING_CSV="ticks.csv", RECOMP_FPS_LIMIT=str(a.host_fps if i == 0 else a.joiner_fps),
                   RECOMP_NET_PORT=str(a.port if i == 0 else a.port + 100 + i), MM3_LIVE_NAME="Host" if i == 0 else f"Real {i}")
        env.update({"RECOMP_NET_HOST": "1", "MM3_TEST_PLAYERS": str(a.standins)} if i == 0
                   else {"RECOMP_NET_PEERS": f"127.0.0.1:{self.meters[i - 1].port}"})
        try:
            self.boot.acquire()
            try:
                session = Session(a.exe, a.game_dir, save_template=a.save_template, timeout=a.timeout, output_root=a.output, env=env)
                g = session.__enter__()
            except BaseException:
                self.boot.release()
                raise
            try:
                self.copies[i] = g
                self.play(i, g)
            except BaseException as error:
                session.__exit__(type(error), error, error.__traceback__)
                raise
            session.__exit__(None, None, None)
        except Exception as error:
            self.errors.append(f"copy {i}: {error!r}"[:400])
            for e in (self.hosted, self.go, self.over):
                e.set()
            self.joined.release()
            self.driving.release()

    def play(self, i, g):
        def press(*steps):
            for button, after in steps:
                g.press(button)
                g.wait(after)
        try:
            g.run({"steps": [{"action": "wait_log", "text": "[MOD] skip_intro: intro", "timeout": 60}]})
            g.wait(8)
        finally:
            self.boot.release()
        press(("start", 3), ("a", 7), ("down", .6), ("down", .6), *[("a", 2.5)] * 4)
        g.run({"steps": [{"action": "wait_log", "text": "[MM3_LIVE] Xbox Live menus", "timeout": 5}]})
        if i == 0:
            press(("down", .6), ("down", .6), ("a", 2))
            press(("a", 1.5), *[("down", .4)] * MODES.index(self.args.mode), *[("a", 1.5)] * 5)
            g.wait(2)
            g.capture()
            self.hosted.set()
            for _ in range(self.args.joiners):
                while not self.joined.acquire(timeout=.5):
                    g.check()
            g.wait(4)
            g.capture()                             # the lobby with everyone in it
            if self.args.joiners > 7:               # and the end of its list
                press(*[("down", .4)] * self.args.joiners)
                g.capture()
            press(("x", 3))
            self.go.set()
        else:
            while not self.hosted.wait(.5):
                g.check()
            g.wait(1 + i)
            press(("a", 3), ("a", 6), ("a", 5), ("x", 1))
            g.capture()
            self.joined.release()
            while not self.go.wait(.5):
                g.check()
        for left in range(18, -1, -1):              # 90 s, less when another copy fails
            try:
                g.wait_player(timeout=5)
                break
            except TimeoutError:
                if self.errors or not left:
                    raise
        self.driving.release()
        while not self.over.wait(.5):
            g.check()

    def measure(self):
        """After everyone is in the race: cars, frame rate and traffic."""
        for _ in range(self.args.joiners + 1):
            self.driving.acquire()
        if self.errors:
            return {}
        time.sleep(12)                              # the start's countdown
        host, start = self.copies[0], time.monotonic()
        early = {i: g.query("cars", 3)["cars"] for i, g in sorted(self.copies.items())}
        before, first = [m.counts() for m in self.meters], {i: timing(g) for i, g in self.copies.items()}
        if self.args.profile:                       # where the game thread's time goes (teleport.c)
            for g in self.copies.values():
                g.request(f"profile {int(self.args.hold)} {g.run_dir / 'profile.txt'}", 2)
        time.sleep(self.args.hold)
        seconds, after = time.monotonic() - start, [m.counts() for m in self.meters]
        result = {"pace": {i: pace(first[i], timing(g)) for i, g in self.copies.items()},
                  "traffic": [rates(*pair) for pair in zip(before, after)]}
        views = {i: g.query("cars", 3)["cars"] for i, g in sorted(self.copies.items())}
        result["apart_at_first"] = {i: apart(early[0], v) for i, v in early.items() if i}
        result["cars"] = {i: len(v) for i, v in views.items()}
        want = 1 + self.args.joiners + self.args.standins
        for i, v in views.items():
            lost = apart(views[0], v)
            # A console sends its own car only, so a stand-in's is not kept in step: cars in a crowd push it
            # differently on each copy. The real players came first and have the lowest numbers.
            real = sorted(c["number"] for c in views[0])[:1 + self.args.joiners]
            result.setdefault("standins_elsewhere", {})[i] = sum(1 for n, m in lost.items() if m and n not in real)
            lost = {n: m for n, m in lost.items() if m is None or n in real}
            if len(v) != want:
                self.errors.append(f"copy {i} has {len(v)} cars, not {want}")
            if lost:
                self.errors.append(f"copy {i} has cars elsewhere than the host (player: metres): {lost}")
        for g in self.copies.values():
            g.capture()
        if self.args.mode not in ("cruise", "checkpoint"):      # over after 25 s (src/mm3_players.c); four pages of results
            time.sleep(max(0, 35 - (time.monotonic() - start)))
            for _ in range(4):
                for g in self.copies.values():
                    g.capture()
                time.sleep(4)
        if result["traffic"]:
            down = max(t["down_kB_s"] for t in result["traffic"])
            result["host_upload_mbit_s"] = {n: upload(down, self.args.joiners, n) for n in (8, 16, 32, FULL_RACE)}
        result["standins_made"] = host.log_text.count("[MM3_PLAYERS] stand-in")
        result["runs"] = {i: str(g.run_dir) for i, g in self.copies.items()}
        return result

    def run(self):
        for m in self.meters:
            m.start()
        threads = [threading.Thread(target=self.copy, args=(i,)) for i in range(self.args.joiners + 1)]
        for t in threads:
            t.start()
        result = {}
        try:
            result = self.measure()
        except Exception as error:
            self.errors.append(f"measuring: {error!r}"[:400])
        finally:
            for e in (self.hosted, self.go, self.over):
                e.set()
            for t in threads:
                t.join()
            for m in self.meters:
                m.running = False
        return dict(result, errors=self.errors)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--exe", required=True)
    p.add_argument("--game-dir", required=True)
    p.add_argument("--save-template", required=True)
    p.add_argument("--port", type=int, default=PORT, help="another for each run at the same time")
    p.add_argument("--output")
    p.add_argument("--standins", type=int, default=30)
    p.add_argument("--joiners", type=int, default=1)
    p.add_argument("--mode", choices=MODES, default="cruise")
    p.add_argument("--host-fps", type=int, default=60)
    p.add_argument("--joiner-fps", type=int, default=30)
    p.add_argument("--hold", type=float, default=15, help="seconds measured in the race")
    p.add_argument("--profile", action="store_true", help="write each copy's profile.txt")
    p.add_argument("--timeout", type=float, default=170)
    args = p.parse_args()
    if args.standins < 0 or args.joiners < 0 or 1 + args.standins + args.joiners > FULL_RACE:
        p.error(f"at most {FULL_RACE} players, host included")
    if args.joiners > 7 and not args.standins:
        p.error("more than 8 players need a stand-in: a test with none hosts the menu's own 8")
    result = Race(args).run()
    print(json.dumps(result, indent=1))
    return 1 if result["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
