"""A linked race with many players on one PC: one real host, a few real joiners, the rest stand-ins.

Usage: python tools/game_test/many_players.py --exe EXE --game-dir DIR --save-template TPL [--standins 30] [--joiners 1]

The host makes the stand-ins itself (MM3_TEST_PLAYERS, src/mm3_players.c): real player objects and cars, with
no console behind them. That covers the player tables, start places, race scripts, frame rate and the traffic a
joiner receives. It does not cover many consoles joining, voice, or a host's own upload: the figure printed for
that is one joiner's traffic times the number of joiners a full race would have. --joiners 7 --standins 0 is an
all-real race, at about one CPU core and 450 MB of video memory each.
Exit 0 when every copy survived, all cars exist, and joiners see them where the host does.
"""
import argparse, json, math, os, select, socket, sys, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))
from tools.game_test.run import Session

PORT = 3075
QUIET = {"RECOMP_APU_DSP": "0", "RECOMP_GPU_POLL_MS": "1", "RECOMP_NET": "nat", "MM3_LIVE_TRACE": "1"}
FULL_RACE = 32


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


def missing(host, joiner, tolerance=8):
    """The host's cars that the joiner does not see near the same place, each of the joiner's used once."""
    left, lost = list(joiner), []
    for car in host:
        near = min(left, key=lambda c: math.hypot(c["x"] - car["x"], c["z"] - car["z"]), default=None)
        if near is None or math.hypot(near["x"] - car["x"], near["z"] - car["z"]) > tolerance:
            lost.append(car)
        else:
            left.remove(near)
    return lost


def frames(session):
    path = session.run_dir / "frames.csv"
    return path.read_bytes().count(b"\n") if path.exists() else 0


class Race:
    def __init__(self, args):
        self.args, self.copies, self.errors = args, {}, []
        self.hosted, self.go, self.over = (threading.Event() for _ in range(3))
        self.boot, self.joined = threading.Semaphore(2), threading.Semaphore(0)
        self.driving = threading.Semaphore(0)
        self.meters = [Meter(PORT) for _ in range(args.joiners)]

    def copy(self, i):
        a = self.args
        env = dict(QUIET, RECOMP_FPS_LIMIT=str(a.host_fps if i == 0 else a.joiner_fps),
                   RECOMP_NET_PORT=str(PORT if i == 0 else PORT + 100 + i), MM3_LIVE_NAME="Host" if i == 0 else f"Real {i}")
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
            press(("down", .6), ("down", .6), ("a", 2), *[("right", .15)] * 30)
            press(*[("a", 1.5)] * 6)
            g.wait(2)
            g.capture()
            self.hosted.set()
            for _ in range(self.args.joiners):
                while not self.joined.acquire(timeout=.5):
                    g.check()
            g.wait(4)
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
        g.wait_player(timeout=90)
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
        before, first = [m.counts() for m in self.meters], {i: frames(g) for i, g in self.copies.items()}
        time.sleep(self.args.hold)
        seconds, after = time.monotonic() - start, [m.counts() for m in self.meters]
        result = {"fps": {i: round((frames(g) - first[i]) / seconds, 1) for i, g in self.copies.items()},
                  "traffic": [rates(*pair) for pair in zip(before, after)]}
        views = {i: g.query("cars", 3)["cars"] for i, g in sorted(self.copies.items())}
        result["cars"] = {i: len(v) for i, v in views.items()}
        want = 1 + self.args.joiners + self.args.standins
        for i, v in views.items():
            lost = missing(views[0], v)
            if len(v) != want:
                self.errors.append(f"copy {i} has {len(v)} cars, not {want}")
            if lost:
                self.errors.append(f"copy {i} does not see {len(lost)} of the host's cars in place")
        for g in self.copies.values():
            g.capture()
        if result["traffic"]:
            down = max(t["down_kB_s"] for t in result["traffic"])
            result["host_upload_estimate_kB_s"] = round(down * (FULL_RACE - 1))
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
    p.add_argument("--output")
    p.add_argument("--standins", type=int, default=30)
    p.add_argument("--joiners", type=int, default=1)
    p.add_argument("--host-fps", type=int, default=60)
    p.add_argument("--joiner-fps", type=int, default=30)
    p.add_argument("--hold", type=float, default=15, help="seconds measured in the race")
    p.add_argument("--timeout", type=float, default=170)
    args = p.parse_args()
    if args.standins < 0 or args.joiners < 0 or 1 + args.standins + args.joiners > FULL_RACE:
        p.error(f"at most {FULL_RACE} players, host included")
    result = Race(args).run()
    print(json.dumps(result, indent=1))
    return 1 if result["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
