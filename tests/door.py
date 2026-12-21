"""End-to-end tests over a real OpenDoors socket with a scripted SyncTERM peer."""
import base64
import fnmatch
import hashlib
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import time
import unittest

DOOR = Path(sys.argv.pop(1)).resolve()
SOURCE = Path(__file__).resolve().parent.parent
APC = b"\x1b_SyncTERM:"
ST = b"\x1b\\"
PROBE = b"\x1b[=7;16n"
CAPS = b"\x1b[=255$p\x1b[18t\x1b[14t\x1b[16t" + APC + b"Q;JXL" + ST
FLUSH = b"A;Flush;C=16"
ID = "42:Alice / Smith"


class Door(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.config = self.root / "stradio.ini"
        self.cache = {}
        self.station("first", "Jazz", ["one.mid", "strange;two.MOD", "3.it",
                                       "4.S3M", "5.wav", "one.mid"])
        self.config.write_text("")

    def station(self, name, title, songs, mode="sequence", group=None):
        folder = self.root / "stations" / name
        folder.mkdir(parents=True, exist_ok=True)
        for track in songs:
            (folder / track).write_bytes((name + track).encode() + bytes(range(256)) * 13)
        metadata = f"name = {title}\n"
        if group is not None:
            metadata += f"group = {group}\n"
        (folder / "station.txt").write_text(
            f"# Demo\n\n{mode}\n{metadata}\n" + "\n".join(songs) + "\n")
        return folder

    def session(self, *args, keys=b"", trigger=b"Off", fail=False, supported=True,
                jxl=False, grid=(80, 24), cell=(8, 16), order=None, status=0, drop=False, corrupt=0,
                listing_filter=None, stalls=(), encoding="IBM437", abort_upload=False,
                listing_delays=()):
        self.audio, self.stores, self.wire = [], [], b""
        self.visible = b""
        peer, child = socket.socketpair()
        with peer, child:
            peer.settimeout(6)
            if stalls:
                child.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
                peer.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
            fd = child.fileno()
            env = os.environ.copy()
            env.pop("BBSDEV_DRP", None)
            options = ["-socket", str(fd), "-username", "Caller", "-port", "1", "-bps", "38400"]
            if drop in ("bbsdev", "chain"):
                path = self.root / ("BBSDEV.DRP" if drop=="bbsdev" else "chain.txt")
                if drop == "bbsdev":
                    env["BBSDEV_DRP"] = str(path)
                    path.write_text(f"1.0\nsocket\n{fd}\nJane\nkey:Jane\n80\n24\nY\nN\n2.1\n\n"
                                    f"{encoding}\nen-US\nSynchronet\nTest BBS\nSysop\n10\n1\nN\n")
                else:
                    path.write_text("42\nJANE\nJANE SMITH\n\n35\nF\n0\n01/01/26\n80\n24\n"
                                    "10\n0\n0\n1\n1\n3600\nnode\ndata\nnode.log\n38400\n"
                                    "1\nTest BBS\nSysop\n0\n0\n0\n0\n0\n0\n8N1\n")
                options = ["-D", path.name, "-SOCKET", str(fd)]
            elif drop:
                (self.root / "door32.sys").write_text(
                    f"2\n{fd}\n38400\nTest BBS\n42\nJane Smith\nJane\n10\n60\n1\n1\n")
                options = ["-D", "door32.sys"]
            proc = subprocess.Popen(
                [DOOR, "--config", self.config, *args, *options],
                cwd=self.root, pass_fds=[fd], env=env, stderr=subprocess.PIPE)
            child.close()
            pending = b""
            acknowledged = False
            try:
                while True:
                    data = peer.recv(65536)
                    if not data:
                        break
                    pending += data
                    self.wire += data
                    # Stop draining the socket while a store is in progress.
                    if stalls and APC + b"C;S;" in pending:
                        time.sleep(stalls[0])
                        stalls = stalls[1:]
                    while True:
                        command = re.search(rb"\x1b_SyncTERM:(.*?)\x1b\\|\x1b\[=7;16n", pending, re.S)
                        if not command:
                            break
                        self.visible += pending[:command.start()]
                        pending = pending[command.end():]
                        cmd = command[1]
                        if cmd is None:
                            peer.sendall(b"\x1b[=7")
                            time.sleep(.002)
                            peer.sendall(b";16;0n" if supported else b"n")
                        elif cmd == b"Q;JXL":
                            w, h = grid
                            x, y = cell
                            reply = (f"\x1b[=255;2$y\x1b[8;{h};{w}t\x1b[4;{(h+1)*y};{w*x}t"
                                     f"\x1b[6;{y};{x}t\x1b[=1;{int(jxl)}-n").encode()
                            peer.sendall(reply)
                        elif cmd.startswith(b"C;L;"):
                            resp = APC + b"C;L\n"
                            for path, blob in self.cache.items():
                                if fnmatch.fnmatchcase(path, cmd[4:]):
                                    md5 = hashlib.md5(blob).hexdigest().encode()
                                    resp += path.split(b"/")[-1] + b"\t" + md5 + b"\n"
                            if listing_delays:
                                for delay in listing_delays:
                                    line, resp = resp.split(b"\n", 1)
                                    peer.sendall(line + b"\n")
                                    time.sleep(delay)
                                listing_delays = ()
                            if listing_filter:
                                # A malformed reply can cause the door to exit immediately.
                                peer.sendall(listing_filter(resp) + ST)
                            else:
                                peer.sendall(resp + ST[:1])
                                time.sleep(.002)
                                peer.sendall(ST[1:])
                        elif cmd.startswith(b"C;S;"):
                            path, data = cmd[4:].split(b";", 1)
                            self.stores.append(path)
                            if abort_upload:
                                # An aborted upload may end mid-Base64 quartet.
                                continue
                            content = base64.b64decode(data, validate=True)
                            self.cache[path] = b"bad" if fail or len(self.stores) == corrupt else content
                        elif cmd.startswith(b"A;"):
                            self.audio.append(cmd)
                        else:
                            self.assertTrue(cmd.startswith(b"C;DrawJXL;"), cmd[:80])
                    if keys and trigger in self.wire:
                        peer.sendall(keys)
                        keys = b""
                    if not acknowledged and b"Cannot save choice" in self.wire:
                        peer.sendall(b"x")
                        acknowledged = True
                    elif not acknowledged and (fail or corrupt) and b"Press a key" in self.wire:
                        peer.sendall(b"x")
                        acknowledged = True
                self.visible += pending
                exit_code = proc.wait(timeout=5)
                self.stderr = proc.stderr.read()
                self.assertEqual(exit_code, status, self.stderr)
                self.assertFalse(keys, "menu never reached")
                self.assertFalse(stalls, "upload did not reach all stalls")
                if order:
                    self.assertEqual([a.split(b";")[1] for a in self.audio], order)
            finally:
                if proc.poll() is None:
                    proc.kill()
                proc.wait()
                proc.stderr.close()

    def test_diagnostics(self):
        log = self.root / "session.log"
        default = self.root / "stradio.log"
        self.session("--start", ID)
        self.assertFalse(self.wire or self.stderr or default.exists())
        self.session("--debug", "--log", log, "--start", ID)
        self.assertFalse(self.wire or default.exists())
        self.assertEqual(self.stderr, log.read_bytes())
        self.assertIn(b"No saved preference", self.stderr)
        self.assertNotIn(ID.encode(), self.stderr)

        self.session("--user", ID, "--debug", "--log", log, keys=b"\r")
        self.assertIn(b"Saved first", self.stderr)
        self.session("--debug", "--log", log, "--start", ID)
        self.assertIn(b"Loaded station first", self.stderr)
        self.assertIn(b"Sent AmbientSequence", self.stderr)
        self.assertIn(b"bytes, 5 entries in", self.stderr)
        self.assertFalse(self.visible)
        self.assertIn(b"Saved first", log.read_bytes())
        self.assertNotIn(ID.encode(), log.read_bytes())
        self.cache.clear()
        self.session("--start", ID, fail=True, status=1)
        self.assertIn(b"Cache verification failed", self.stderr)
        self.assertEqual(default.read_bytes(), self.stderr)
        self.assertFalse(self.visible or self.audio)

    def test_save_error(self):
        (self.root / "users").write_text("file instead of a directory")
        self.session("--user", ID, keys=b"\r", status=1)
        self.assertIn(b"Cannot save choice", self.wire)
        self.assertIn(b"not a directory", self.stderr)
        self.assertEqual((self.root / "stradio.log").read_bytes(), self.stderr)

    def test_missing_bbsdev_socket(self):
        # A valid drop file alone cannot pass a descriptor to the child.
        path = self.root / "BBSDEV.DRP"
        path.write_text("1.0\nsocket\n96\nJane\nkey:Jane\n80\n24\nY\nN\n2.1\n\n"
                        "IBM437\nen-US\nSynchronet\nTest BBS\nSysop\nsysop\n2\nN\n")
        result = subprocess.run([DOOR, "-D", path, "-SOCKET", "96"],
                                cwd=self.root, env=dict(os.environ, BBSDEV_DRP=str(path)),
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 1)
        self.assertIn(b"BBSDEV.DRP socket 96 was not inherited", result.stderr)
        self.assertFalse(result.stdout)
        self.assertEqual((self.root / "stradio.log").read_bytes(), result.stderr)

    def test_lost_connection(self):
        peer, child = socket.socketpair()
        with peer, child:
            peer.settimeout(5)
            fd = child.fileno()
            env = os.environ.copy()
            env.pop("BBSDEV_DRP", None)
            with subprocess.Popen(
                    [DOOR, "--user", ID, "-socket", str(fd), "-username", "Caller",
                     "-port", "1", "-bps", "38400"], cwd=self.root,
                    pass_fds=[fd], env=env, stderr=subprocess.PIPE) as proc:
                child.close()
                try:
                    self.assertEqual(peer.recv(len(PROBE), socket.MSG_WAITALL), PROBE)
                    peer.close()
                    _, err = proc.communicate(timeout=5)
                finally:
                    if proc.poll() is None:
                        proc.kill()
                self.assertEqual(proc.returncode, 1)
                self.assertIn(b"no carrier", err)
                self.assertEqual((self.root / "stradio.log").read_bytes(), err)

    def test_synchronet(self):
        ini = (SOURCE / "install-xtrn.ini").read_text()
        self.assertIn("cmd = stradio%. --user %0 -D %f -SOCKET %h", ini)
        for name in ("bbsdev", "chain"):
            self.session("--user", "42", keys=b"\r", drop=name)
            self.assertEqual(self.audio[0], FLUSH)
            self.session("--start", "42", drop=name)
            self.assertEqual(self.audio[0], FLUSH)
            self.assertFalse(self.stores or self.visible)
        self.session("--auto", keys=b"\r", drop="bbsdev")
        self.session("--start", "key:Jane", drop="bbsdev")
        self.assertEqual(self.audio[0], FLUSH)

    def test_drop_file_and_credits(self):
        (self.root / "stations/first/CREDITS.txt").write_text("Music by Jane Smith")
        self.session("--auto", keys=b"\r\x00", drop=True)
        self.assertTrue(self.stores[0].endswith(b"/CREDITS.txt"))
        self.assertFalse(any(b"CREDITS" in command for command in self.audio))
        self.assertLess(self.wire.index(b"C;L;" + self.stores[0]), self.wire.index(FLUSH))
        previous = self.tracks()
        self.session("--start", "42:Jane Smith", drop=True)
        self.assertEqual(self.tracks(), previous)
        self.assertEqual(self.audio[-1], b"A;AmbientSequence")
        self.assertFalse(self.stores or self.visible)
        # An attribution update must verify before starting cached music.
        (self.root / "stations/first/CREDITS.txt").write_text("Revised credits")
        self.session("--start", "42:Jane Smith", drop=True, fail=True, status=1)
        self.assertEqual(len(self.stores), 1)
        self.assertFalse(self.audio or self.visible)

    def tracks(self):
        return [cmd for cmd in self.audio if cmd.startswith((b"A;AmbientMIDI;", b"A;AmbientPCM;",
                                                            b"A;AmbientModule;"))]

    def test_auto_cache_and_off(self):
        self.session("--start", ID)
        self.assertFalse(self.wire)
        order = [b"Flush", b"AmbientMIDI", b"AmbientModule", b"AmbientModule", b"AmbientModule",
                 b"AmbientPCM", b"AmbientMIDI", b"AmbientSequence"]
        cold = order[:2] + order[-1:] + order[2:-1]
        self.session("--auto", "--user", ID, keys=b"\r", order=cold)
        self.assertIn(CAPS, self.wire)
        self.assertIn(b"Uploading file 5 of 5", self.wire)
        self.assertEqual(self.audio[0], FLUSH)
        self.assertEqual(self.audio[1], self.audio[-1])
        self.assertEqual(len(self.stores), 5)
        self.assertLess(self.wire.index(b"C;L;" + self.stores[0]), self.wire.index(FLUSH))
        self.assertLess(self.wire.index(b"A;AmbientSequence"), self.wire.index(b"C;S;" + self.stores[1]))
        self.assertEqual(self.wire.count(APC + b"C;L;"), 6)
        original = self.tracks()
        for i, path in enumerate(self.stores):
            store = self.wire.index(APC + b"C;S;" + path)
            verify = self.wire.index(APC + b"C;L;" + path + ST)
            queue = self.wire.index(APC + original[i] + ST)
            self.assertLess(store, verify)
            self.assertLess(verify, queue)
            if i + 1 < len(self.stores):
                self.assertLess(queue, self.wire.index(APC + b"C;S;" + self.stores[i + 1]))
        self.session("--auto", "--user", ID, order=order)
        self.assertEqual(self.tracks(), original)
        self.assertEqual(self.wire.count(APC + b"C;L;"), 1)
        self.assertFalse(self.stores or self.visible)
        self.session("--start", "42:Bob")
        self.assertFalse(self.wire)
        (self.root / "stations/first/one.mid").write_bytes(b"changed")
        self.session("--start", ID, order=order)
        self.assertEqual(len(self.stores), 1)
        self.assertEqual(self.cache[self.stores[0]], b"changed")
        self.assertFalse(self.visible)
        self.session("--user", ID, keys=b"\x1b[F\r")
        self.assertEqual(self.audio, [FLUSH])
        self.session("--start", ID)
        self.assertFalse(self.wire)

    def test_slow_upload(self):
        folder = self.station("first", "Jazz", ["slow.mid"])
        song = os.urandom(100_000)
        (folder / "slow.mid").write_bytes(song)
        self.session("--user", ID, keys=b"\r\x00", stalls=(2.5,), drop=True)
        self.assertEqual(list(self.cache.values()), [song])
        self.assertEqual(self.audio[-1], b"A;AmbientSequence")
        self.assertNotIn(b"Cache update failed", self.wire)

    @unittest.skipUnless(os.environ.get("STRADIO_SLOW_TESTS"), "takes over a minute")
    def test_stalled_upload_aborts(self):
        folder = self.station("first", "Jazz", ["slow.mid"])
        (folder / "slow.mid").write_bytes(os.urandom(100_000))
        self.session("--user", ID, keys=b"\r", stalls=(62,), status=1, abort_upload=True)
        self.assertIn(b"60 seconds", self.stderr)
        self.assertNotIn(b"Press a key", self.wire)
        self.assertFalse(self.audio)
        self.assertEqual(len(self.stores), 1)
        self.assertTrue(self.wire.endswith(b"\x1b[?7;25;33u"))

    @unittest.skipUnless(os.environ.get("STRADIO_SLOW_TESTS"), "takes over 200 seconds")
    def test_upload_outlasts_inactivity(self):
        folder = self.station("first", "Jazz", ["slow.mid"])
        song = os.urandom(200_000)
        (folder / "slow.mid").write_bytes(song)
        self.session("--user", ID, keys=b"\r", stalls=(42,) * 5)
        self.assertEqual(list(self.cache.values()), [song])
        self.assertEqual(self.audio[-1], b"A;AmbientSequence")

    def test_large_listing(self):
        songs = [f"{i:02} A rather long Sierra track title number {i}.mid" for i in range(56)]
        self.station("first", "Jazz", songs)
        self.session("--user", ID, keys=b"\r")
        self.assertEqual(len(self.stores), len(songs))
        self.session("--start", ID)
        self.assertFalse(self.stores or self.visible)
        self.assertEqual(len(self.tracks()), len(songs))

    @unittest.skipUnless(os.environ.get("STRADIO_SLOW_TESTS"), "takes over 30 seconds")
    def test_slow_listing(self):
        self.session("--user", ID, keys=b"\r")
        tracks = self.tracks()
        self.session("--start", ID, listing_delays=(16, 16))
        self.assertEqual(self.tracks(), tracks)
        self.assertFalse(self.stores or self.visible or self.stderr)

    def test_utf8_display(self):
        rows = [bytes(range(128, 192)), bytes(range(192, 256))]
        (self.root / "demo.txt").write_bytes(b"\r\n".join(rows))
        self.config.write_text("[display]\nfile=demo.txt\nsize=80x24\nmenu=3,4,20,4\n")
        self.session("--user", ID, keys=b"\r", drop="bbsdev", encoding="UTF-8")
        for row in rows:
            self.assertIn(row.decode("cp437").encode(), self.visible)
        self.assertEqual(self.audio[0], FLUSH)

    def test_listing_missing_line_feeds(self):
        self.station("first", "Jazz", ["one.mid", "two.mid", "three.mid"])
        self.session("--user", ID, keys=b"\r")
        tracks = self.tracks()
        # RLogin can drop the LF after the header or any individual record.
        for mask in range(16):
            def relay(reply):
                lines = reply.splitlines(keepends=True)
                return b"".join(line[:-1] if mask & (1 << i) else line
                                for i, line in enumerate(lines))

            with self.subTest(mask=mask):
                self.session("--start", ID, listing_filter=relay)
                self.assertFalse(self.stores or self.stderr or self.visible)
                self.assertEqual(self.tracks(), tracks)

        # An unreadable stale cache entry has an empty checksum.
        self.session("--start", ID, listing_filter=lambda reply: reply + b"old.mid\t\n")
        self.assertFalse(self.stores or self.stderr)
        self.assertEqual(self.tracks(), tracks)

        # Empty listing and individual file verification without any LFs.
        self.cache.clear()
        self.session("--start", ID, listing_filter=lambda reply: reply.replace(b"\n", b""))
        self.assertEqual(len(self.stores), 3)
        self.assertEqual(self.tracks(), tracks)
        self.assertFalse(self.stderr or self.visible)

    def test_listing_invalid_checksum(self):
        self.session("--user", ID, keys=b"\r")
        for checksum in (b"0" * 31, b"g" * 32):
            self.session("--start", ID, status=1,
                         listing_filter=lambda reply: APC + b"C;L\nfile\t" + checksum + b"\n")
            self.assertIn(b"Missing or invalid SyncTERM cache listing", self.stderr)
            self.assertIn(b"malformed reply", self.stderr)
            self.assertFalse(self.audio or self.stores)
            self.assertEqual(self.visible, ST)

    def test_partial_cache(self):
        self.station("first", "Jazz", ["a.mid", "b.mid", "c.mid", "a.mid"])
        self.session("--user", ID, keys=b"\r")
        original = self.tracks()
        a, b, _ = self.stores
        del self.cache[b]
        self.session("--start", ID)
        self.assertFalse(self.visible)
        self.assertEqual(self.stores, [b])
        self.assertEqual(self.tracks(), original)
        self.assertEqual(self.audio, [FLUSH, original[0], b"A;AmbientSequence", *original[1:]])
        self.assertLess(self.wire.index(b"A;AmbientSequence"), self.wire.index(b"C;S;"))
        self.assertLess(self.wire.index(b"C;L;" + b), self.wire.index(original[1]))

        # Shuffle can start with a later cached track even when the first is missing.
        self.station("first", "Jazz", ["a.mid", "b.mid", "c.mid", "a.mid"], "shuffle")
        del self.cache[a]
        self.session("--auto", "--user", ID)
        self.assertFalse(self.visible)
        self.assertEqual(self.stores, [a])
        self.assertEqual(self.audio, [FLUSH, original[1], original[2], b"A;AmbientShuffle",
                                      original[0], original[3]])
        self.assertLess(self.wire.index(b"A;AmbientShuffle"), self.wire.index(b"C;S;"))

    def test_upload_display(self):
        self.station("first", "Night Shift", ["intro.mid", "song two.mid", "intro.mid"])
        self.session("--user", ID, keys=b"\r")
        self.assertIn(b"Uploading file 1 of 2", self.visible)
        self.assertIn(b"Uploading file 2 of 2", self.visible)
        self.assertIn(b"song two.mid", self.visible)
        self.assertIn(b"1 of 3 tracks queued", self.visible)
        self.assertIn(b"3 of 3 tracks queued", self.visible)
        self.assertIn(b"50%", self.visible)
        self.assertIn(b"100%", self.visible)
        self.assertLess(self.wire.index(b"1 of 3 tracks queued"), self.wire.index(b"C;S;" + self.stores[1]))
        self.cache.clear()
        (self.root / "demo.txt").write_text("Art")
        self.config.write_text("[display]\nfile=demo.txt\nsize=80x24\nmenu=3,4,8,1\nkeys=yes\n")
        self.session("--user", ID, trigger=b"Night Sh", keys=b"\r")
        self.assertIn(b"2/2", self.visible)
        self.assertNotIn(b"\x1b[5;3H", self.visible)

    def test_late_verification_failure(self):
        self.session("--user", ID, keys=b"\r")
        previous = self.tracks()
        self.station("second", "Soul", ["start.mid", "bad.mid", "last.mid"])
        self.session("--user", ID, keys=b"\x1b[B\r", corrupt=2, status=1)
        self.assertEqual(len(self.stores), 2)
        self.assertEqual(self.audio, [FLUSH, b"A;AmbientMIDI;" + self.stores[0], b"A;AmbientSequence"])
        self.assertIn(b"Cache update failed", self.visible)
        self.assertIn(b"Cache verification failed", self.stderr)
        self.session("--start", ID)
        self.assertEqual(self.tracks(), previous)
        self.assertFalse(self.stores or self.visible)

    def test_cancel_and_stale_default_id(self):
        self.session("--auto", keys=b"\r")
        self.session("--auto")
        self.assertFalse(self.visible)
        self.assertEqual(self.audio[0], FLUSH)
        self.session(keys=b"\x1b")
        self.assertFalse(self.audio)
        (self.root / "stations/first").rename(self.root / "stations/renamed")
        self.session("--auto", keys=b"q")
        self.assertIn(CAPS, self.wire)
        self.assertFalse(self.audio)

    def test_no_flush_on_error(self):
        self.session("--user", ID, keys=b"\r")
        self.station("second", "Soul", ["one.mid"], "shuffle")
        self.session("--user", ID, keys=b"\x1b[B\r", fail=True, status=1)
        self.assertFalse(self.audio)
        self.assertIn(b"Cache update failed", self.wire)
        self.session("--start", ID)
        self.assertEqual(self.audio[-1], b"A;AmbientSequence")
        self.assertFalse(self.stores)
        self.cache.clear()
        self.session("--start", ID, fail=True, status=1)
        self.assertFalse(self.audio or self.visible)
        self.session("--auto", "--user", ID, supported=False)
        self.assertEqual(self.wire, PROBE)

    def test_station_groups(self):
        self.station("space", "Space Quest", ["space.mid"], group="sierra")
        kings = self.station("kings", "King's Quest", ["king.mid"])
        (kings / "station.txt").write_text("sequence\nGROUP = Sierra  \nname=King's Quest\nking.mid\n")
        self.station("rock", "Rock", ["guitar.wav"], group="Albums")
        self.station("last", "Zebra", ["z.mid"])
        self.session("--user", ID, keys=b"q")
        labels = [b"[Albums]", b"Jazz", b"[Sierra]", b"Zebra", b"Off"]
        positions = [self.visible.index(label) for label in labels]
        self.assertEqual(positions, sorted(positions))
        for hidden in (b"[sierra]", b"Rock", b"Quest"):
            self.assertNotIn(hidden, self.visible)
        self.assertFalse(self.audio or self.stores)

        # Open Sierra, choose the second station, and save its directory ID.
        self.session("--user", ID, keys=b"\x1b[B\x1b[B\r\x1b[B\r")
        self.assertIn(b"Esc: Back", self.visible)
        self.assertLess(self.visible.index(b"King's Quest"), self.visible.index(b"Space Quest"))
        self.assertIn(b"space.mid", self.audio[1])
        pref = self.root / "users" / hashlib.md5(ID.encode()).hexdigest()
        self.assertEqual(pref.read_text(), "space\n" + ID)
        previous = self.audio
        self.session("--user", ID, trigger=b"Space Quest", keys=b"Q")
        self.assertIn(b"\x1b[0;30;106mSpace Quest", self.visible)
        self.assertNotIn(b"Off", self.visible)
        self.assertFalse(self.audio or self.stores)
        self.session("--user", ID, trigger=b"Space Quest", keys=b"\x1bq")
        self.assertIn(b"\x1b[0;30;106m[Sierra]", self.visible)
        self.assertFalse(self.audio or self.stores)

        # Moving the station to a different group leaves the preference and cache intact.
        self.station("space", "Space Quest", ["space.mid"], group="Albums")
        for args in [("--auto", "--user", ID), ("--start", ID)]:
            self.session(*args)
            self.assertEqual(self.audio, previous)
            self.assertFalse(self.visible or self.stores)
        self.session("--user", ID, trigger=b"Space Quest", keys=b"\x1b\x1b[F\r")
        self.assertIn(b"Rock", self.visible)
        self.assertEqual(self.audio, [FLUSH])
        self.assertFalse(pref.exists())

    def test_group_scroll_and_back(self):
        (self.root / "demo.txt").write_text("demo")
        self.config.write_text("[display]\nfile=demo.txt\nsize=80x24\nmenu=3,4,12,2\n")
        self.station("single", "Games", ["single.mid"])
        for i in range(5):
            self.station(f"game{i}", f"Game {i}", [f"track{i}.mid"], group="Games")
        # A station with the same name as the group is independently selectable.
        self.session("--user", ID, trigger=b"[Games]", keys=b"\r")
        self.assertIn(b"single.mid", self.audio[1])
        self.session("--user", ID, trigger=b"[Games]", keys=b"\x1b[B\r\x1b[6~\x1b[F\r")
        self.assertIn(b"\x1b[5;3H\x1b[0;97;44mGame 2", self.visible)
        self.assertIn(b"track4.mid", self.audio[1])
        self.assertNotIn(b"Off", self.visible)
        self.session("--user", ID, trigger=b"Game 4", keys=b"\x1b\x1b[B\r")
        self.assertIn(b"\x1b[5;3H\x1b[0;97;44m[Games]", self.visible)
        self.assertIn(b"one.mid", self.audio[1])

    def test_invalid_group(self):
        for i, group in enumerate([" ", "bad\x1bname", "x" * 256]):
            self.station(f"bad{i}", "Invalid", ["bad.mid"], group=group)
        self.session(keys=b"q")
        self.assertEqual(self.stderr.count(b"Skipping invalid station"), 3)
        self.assertIn(b"Jazz", self.visible)

    def test_scroll_and_types(self):
        (self.root / "demo.txt").write_bytes(b"demo\r\n")
        self.config.write_text("[display]\nfile=demo.txt\nsize=80x24\nmenu=3,4,8,2\n"
                               "normal=7,1\nselected=14,4\n")
        for label in ["Zebra", "blues", "Country", "Disco"]:
            self.station(label, label, ["a.ext"], "shuffle")
        (self.root / "stations/Disco/station.txt").write_text(
            "shuffle\npcm: a.ext\nmidi: a.ext\nmodule: a.ext\n")
        self.session(keys=b"\x1b[6~\r", trigger=b"Country",
                     order=[b"Flush", b"AmbientPCM", b"AmbientMIDI", b"AmbientModule", b"AmbientShuffle"])
        self.assertIn(b"\x1b[4;3H\x1b[0;93;41mblues   ", self.wire)
        self.assertIn(b"\x1b[5;3H\x1b[0;93;41mDisco   ", self.wire)
        self.assertEqual(len(self.stores), 1)

    def test_layout(self):
        (self.root / "demo.jxl").write_bytes(b"fixture")
        (self.root / "demo.bin").write_bytes(b"\x1b\x9f" * 80 * 24)
        (self.root / "demo.txt").write_text("TEXT ART")
        def configure(w, h, ice):
            self.config.write_text(
                "[display]\nfile=demo.txt\nsize=80x24\nmenu=1,1,24,4\n"
                f"[display]\nfile=demo.bin\nsize=80x24\nmenu=3,4,24,4\nice={ice}\n"
                f"[display]\nfile=demo.jxl\nsize={w}x{h}\nmenu=12,14,200,90\n")
        configure(640, 384, "yes")
        self.session(keys=b"q", jxl=True)
        self.assertIn(b"C;DrawJXL;DX=0;DY=0;", self.wire)
        self.assertIn(b"\x1b[2;3H\x1b[0;97;44mJazz", self.wire)
        self.session(keys=b"q", jxl=True, grid=(100, 30))
        self.assertIn(b"C;DrawJXL;DX=80;DY=48;", self.wire)
        self.assertIn(b"\x1b[5;13H\x1b[0;97;44mJazz", self.wire)
        self.assertFalse(self.stores)
        self.session(keys=b"q")
        self.assertIn(b"\x1b[0;97;104m\x00\x1b", self.wire)
        configure(320, 200, "no")
        self.session(keys=b"q", jxl=True)
        self.assertIn(b"\x1b[0;97;44;5m\x00\x1b", self.wire)
        (self.root / "demo.bin").write_bytes(b"short")
        self.session(keys=b"q", jxl=True)
        self.assertIn(b"TEXT ART", self.wire)

    def test_limit_and_invalid_stations(self):
        self.station("full", "A full", ["repeat.mod"] * 128)
        self.station("overflow", "A bad", ["repeat.mod"] * 129)
        for name, song in [("empty",""),("missing","absent.mid"),("escape","../first/one.mid")]:
            folder = self.station(name, "A bad", [])
            (folder / "station.txt").write_text("sequence\nname=A bad\n"+song)
        bad = self.station("links", "A bad", [])
        (bad / "link.mid").symlink_to(self.root / "missing.mid")
        (bad / "station.txt").write_text("sequence\nname=A bad\nlink.mid")
        self.session(keys=b"\r")
        self.assertNotIn(b"A bad", self.wire)
        self.assertEqual(len(self.audio),130)
        self.assertEqual(len(self.stores),1)

    def test_linked_library(self):
        # All station names, IDs and type inference use the visible link name.
        library = self.root / "library"
        library.mkdir()
        catalog = self.root / "catalog"
        (self.root / "stations").rename(catalog)
        (self.root / "stations").symlink_to(catalog, target_is_directory=True)
        folder = library / "external"
        folder.mkdir()
        (catalog / "A radio").symlink_to(folder, target_is_directory=True)
        (library / "list").write_text("sequence\nmusic.mid\n")
        (library / "notes").write_text("credits")
        (library / "song").write_bytes(b"MThd")
        for link, target in [("station.txt","list"), ("music.mid","song"), ("CREDITS.txt","notes")]:
            (folder / link).symlink_to("../" + target)
        (library / "config").write_text("[display]\nfile=screen.txt\nsize=80x24\nmenu=5,6,20,7\n")
        self.config.unlink()
        self.config.symlink_to(library / "config")
        (library / "art").write_text("Linked display")
        (self.root / "screen.txt").symlink_to(library / "art")
        (self.root / "users").symlink_to(library, target_is_directory=True)
        pref = library / "my preference"
        pref.touch()
        link = library / hashlib.md5(ID.encode()).hexdigest()
        link.symlink_to(pref)
        self.session("--auto","--user",ID,keys=b"\r")
        self.assertIn(b"Linked display", self.wire)
        self.assertTrue(link.is_symlink())
        self.assertEqual(pref.read_text(), "A radio\n"+ID)
        self.assertIn(b"credits", self.cache.values())
        self.assertIn(b"MThd", self.cache.values())
        self.assertTrue(self.audio[1].startswith(b"A;AmbientMIDI;"))
        self.session("--start",ID)
        self.assertFalse(self.stores or self.visible)
        # A sysop may switch the target without changing the station or track name.
        (library / "new song").write_bytes(b"MThd changed")
        (folder / "music.mid").unlink()
        (folder / "music.mid").symlink_to("../new song")
        self.session("--start", ID)
        self.assertFalse(self.visible)
        self.assertEqual(len(self.stores), 1)
        self.assertEqual(self.cache[self.stores[0]], b"MThd changed")
        self.assertTrue(self.audio[1].startswith(b"A;AmbientMIDI;"))
        self.session("--user",ID,keys=b"\x1b[F\r")
        self.assertTrue(link.is_symlink())
        self.assertFalse(pref.read_bytes())

    def test_assets(self):
        self.assertEqual((SOURCE / "screens/radio.bin").stat().st_size, 3840)
        for directory in ("classical", "cinema", "afterhours", "chipwave"):
            station = SOURCE / "stations" / directory / "station.txt"
            mode, name, a, b, c = [s for s in station.read_text().splitlines() if s]
            self.assertIn(mode, ("sequence","shuffle"))
            credits = (station.parent / "CREDITS.txt").read_text()
            for song in [a,b,c]:
                data = (station.parent / song).read_bytes()
                self.assertIn(song, credits)
                if "(MIDI)" in name:
                    self.assertEqual(data[:4], b"MThd")
                else:
                    self.assertIn("(Module)", name)
                    self.assertTrue(data.startswith(b"IMPM") or data[44:48]==b"SCRM"
                                    or data[1080:1084] in (b"M.K.", b"4CHN"))


if __name__ == "__main__":
    unittest.main()
