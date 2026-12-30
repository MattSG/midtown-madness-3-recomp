"""tools/game_test/many_players.py without the game: its comparison and its traffic meter."""
import os, socket, sys, unittest
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from tools.game_test.many_players import Meter, apart, rates, upload


def car(number, x, z):
    return {"number": number, "x": x, "z": z}


class ManyPlayers(unittest.TestCase):
    def test_apart(self):
        host = [car(1, 0, 0), car(2, 3, 0), car(3, 100, 0)]
        self.assertEqual(apart(host, [car(3, 101, 0), car(2, 3, 1), car(1, 0, 1)]), {})
        self.assertEqual(apart(host, [car(1, 100, 0), car(3, 100, 0)]), {1: 100, 2: None})

    def test_upload(self):
        self.assertEqual((upload(2, 1, 32), upload(6, 3, 64)), (15.4, 63.5))

    def test_meter(self):
        relay, joiner = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(2))
        for s in (relay, joiner):
            s.bind(("127.0.0.1", 0))
            s.settimeout(3)
        meter = Meter(relay.getsockname()[1])
        meter.start()
        before = meter.counts()
        joiner.sendto(b"hello", ("127.0.0.1", meter.port))
        data, sender = relay.recvfrom(100)
        relay.sendto(b"x" * 1400, sender)
        self.assertEqual((data, len(joiner.recvfrom(2000)[0])), (b"hello", 1400))
        self.assertEqual(meter.counts()[:3], (1400, 5, 1))
        self.assertEqual(rates((0, 0, 0, 0), (2000, 1000, 10, 2)), {"down_kB_s": 1, "up_kB_s": .5, "down_packets_s": 5})
        self.assertGreater(meter.counts()[3], before[3] - 1)
        meter.running = False
        meter.join(3)
        relay.close(), joiner.close()


if __name__ == "__main__":
    unittest.main()
