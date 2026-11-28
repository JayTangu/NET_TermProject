"""Depth output layout and live progress black-box tests (test fixtures only)."""
from collections import Counter
from pathlib import Path
import re
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import unittest

from test_phase1 import EXE, PNG, ROOT, Server, response
from test_phase2 import Elements

BODY = b'x' * 10000
SITE = b'<img src="/icon.png"><a href="/slow">child</a>'
STATS = re.compile(r'OVERALL files=(\d+) saved=(\d+)B received=(\d+)B elapsed=([\d.]+)s speed=([\d.]+)B/s active=(\d+) pending=(\d+) errors=(\d+) skipped=(\d+) phase=(.+)')
METRICS = re.compile(r'Bytes: (\d+)/(\d+|N/A) \| Progress: ([\d.]+%|N/A) \| Speed: ([\d.]+) B/s \| ETA: ([\d.]+s|N/A)')


class Fixture(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(5)
        packet = b''
        try:
            while b'\r\n\r\n' not in packet:
                data = self.request.recv(4096)
                if not data:
                    return
                packet += data
            target = packet.split(b' ', 2)[1].decode()
            with self.server.lock:
                self.server.requests.append(target)
            if target in ['/slow', '/unknown', '/chunked', '/truncated']:
                headers = b'HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n'
                if target == '/chunked':
                    headers += b'Transfer-Encoding: chunked\r\n'
                elif target != '/unknown':
                    headers += b'Content-Length: 10000\r\n'
                self.request.sendall(headers + b'\r\n')
                count = 2 if target == '/truncated' else 10
                for _ in range(count):
                    self.request.sendall(b'3e8\r\n' + b'x' * 1000 + b'\r\n' if target == '/chunked' else b'x' * 1000)
                    time.sleep(.12)
                if target == '/chunked':
                    self.request.sendall(b'0\r\n\r\n')
            elif target == '/idle':
                time.sleep(.9)
                self.request.sendall(response(b'ok'))
            elif target == '/site':
                self.request.sendall(response(SITE, b'text/html'))
            elif target == '/aliases':
                self.request.sendall(response(b'<img src="/a"><img src="/b"><img src="/slow">', b'text/html'))
            elif target in ['/a', '/b']:
                self.request.sendall(b'HTTP/1.1 302 Found\r\nLocation: /slow\r\n\r\n')
            elif target == '/failure-site':
                self.request.sendall(response(b'<img src="/truncated"><img src="/icon.png">', b'text/html'))
            elif target == '/excluded':
                self.request.sendall(response(b'<img src="http://localhost/never.png">', b'text/html'))
            elif target == '/icon.png':
                self.request.sendall(response(PNG, b'image/png'))
            elif target == '/empty':
                self.request.sendall(response(b''))
            elif target == '/':
                self.request.sendall(response(b'<a href="/child">child</a>', b'text/html'))
            elif target == '/child':
                self.request.sendall(response(b'<img src="/icon.png"><a href="/grandchild">next</a><a href="/">root</a>', b'text/html'))
            elif target == '/grandchild':
                self.request.sendall(response(b'<img src="/icon.png"><a href="/child">back</a>', b'text/html'))
            else:
                self.request.sendall(b'HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n')
        except OSError:
            pass


class Phase4(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = Server(('127.0.0.1', 0), Fixture)
        cls.server.lock = threading.Lock()
        cls.server.requests = []
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = 'http://127.0.0.1:' + str(cls.server.server_address[1])

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='wd4-')
        self.addCleanup(self.temp.cleanup)
        self.output = Path(self.temp.name) / '結果 space'
        with self.server.lock:
            self.server.requests.clear()

    def run_stream(self, target, depth=0, expected=0, mode=None):
        args = [str(EXE), self.base + target, str(self.output), '--depth', str(depth)]
        if mode: args.append('--' + mode)
        start = time.monotonic()
        process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding='utf-8')
        self.lines = []
        def read_output():
            for line in process.stdout:
                self.lines.append((time.monotonic() - start, line.rstrip('\n')))
        reader = threading.Thread(target=read_output, daemon=True)
        reader.start()
        try:
            process.wait(timeout=12)
            reader.join(timeout=3)
            self.assertFalse(reader.is_alive(), 'Progress output reader did not finish.')
            self.stderr = process.stderr.read()
            self.text = '\n'.join(line for _, line in self.lines)
            self.assertEqual(process.returncode, expected, (self.text, self.stderr))
            self.assertFalse(list(self.output.rglob('*.part')))
            self.assertNotIn('\x1b[', self.text, 'Redirected output must not contain ANSI controls.')
            self.stats = [match for _, line in self.lines if (match := STATS.fullmatch(line))]
            self.metrics = [match for _, line in self.lines if (match := METRICS.search(line))]
            self.assertTrue(self.stats, self.text)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            reader.join(timeout=3)
            process.stdout.close()
            process.stderr.close()

    def test_actual_depth_directories_in_one_run(self):
        self.run_stream('/', 2)
        root = Path(re.search(r'^Saved: (.+)$', self.text, re.M)[1])
        self.assertTrue(root.parent.name.startswith('h_'))
        self.assertEqual(root.parent.parent, self.output)
        self.assertFalse((self.output / 'depth_0').exists())
        child = next((self.output / 'depth_1').rglob('*child~*.html'))
        grandchild = next((self.output / 'depth_2').rglob('*grandchild~*.html'))
        image = next((self.output / 'depth_1').rglob('*.png'))
        self.assertFalse(list((self.output / 'depth_2').rglob('*.png')), 'Shared image must stay at its minimum depth.')
        def local(parent, value):
            path = (parent.parent / value.split('#', 1)[0]).resolve()
            self.assertTrue(path.is_relative_to(self.output.resolve()))
            self.assertTrue(path.is_file())
            return path
        self.assertEqual(local(root, Elements(root.read_text()).values('a', 'href')[0]), child)
        links = Elements(child.read_text())
        self.assertEqual(local(child, links.values('a', 'href')[0]), grandchild)
        self.assertEqual(local(child, links.values('a', 'href')[1]), root)
        self.assertEqual(local(child, links.values('img', 'src')[0]), image)
        links = Elements(grandchild.read_text())
        self.assertEqual(local(grandchild, links.values('a', 'href')[0]), child)
        self.assertEqual(local(grandchild, links.values('img', 'src')[0]), image)
        self.assertEqual(Counter(self.server.requests), Counter(['/', '/child', '/grandchild', '/icon.png']))

    def test_depth_zero_uses_output_root(self):
        self.run_stream('/', 0)
        root = Path(re.search(r'^Saved: (.+)$', self.text, re.M)[1])
        self.assertEqual(root.parent.parent, self.output)
        self.assertFalse((self.output / 'depth_0').exists())
        self.assertFalse((self.output / 'depth_1').exists())
        self.assertFalse((self.output / 'depth_2').exists())

    def test_depth_one_does_not_create_depth_two(self):
        self.run_stream('/', 1)
        self.assertTrue((self.output / 'depth_1').is_dir())
        self.assertFalse((self.output / 'depth_0').exists())
        self.assertFalse((self.output / 'depth_2').exists())

    def test_existing_same_depth_is_preserved(self):
        self.run_stream('/', 1)
        page = Path(re.search(r'^Saved: (.+)$', self.text, re.M)[1])
        original = page.read_bytes()
        self.run_stream('/', 1, mode='resume')
        self.assertEqual(page.read_bytes(), original)
        self.assertIn('Restored (no HTTP request)', self.text)

    def test_known_length_live_percent_speed_eta(self):
        self.run_stream('/slow')
        partial = [m for m in self.metrics if m[2] == '10000' and 0 < int(m[1]) < 10000]
        self.assertGreaterEqual(len(partial), 2, self.text)
        for item in partial:
            received = int(item[1])
            self.assertAlmostEqual(float(item[3][:-1]), received / 100, delta=.1)
            speed = float(item[4])
            self.assertGreater(speed, 0)
            self.assertNotEqual(item[5], 'N/A')
            self.assertAlmostEqual(float(item[5][:-1]), (10000 - received) / speed, delta=.11)
        times = [t for t, line in self.lines if 'Bytes:' in line and '/10000' in line]
        self.assertLess(min(times), .9, 'Progress must arrive before download finishes.')
        self.assertIn('[Completed]', self.text)
        self.assertIn('Progress: 100.0%', self.text)
        self.assertEqual(int(self.stats[-1][3]), len(BODY))

    def test_unknown_length_uses_na(self):
        self.run_stream('/unknown')
        partial = [m for m in self.metrics if m[2] == 'N/A' and int(m[1]) > 0]
        self.assertTrue(partial, self.text)
        for item in partial:
            self.assertEqual(item[3], 'N/A')
            self.assertEqual(item[5], 'N/A')
        self.assertEqual(int(self.stats[-1][1]), 1)
        self.assertEqual(int(self.stats[-1][2]), len(BODY))

    def test_chunked_reports_decoded_body_bytes(self):
        self.run_stream('/chunked')
        self.assertEqual(int(self.stats[-1][3]), len(BODY))
        self.assertEqual(int(self.stats[-1][2]), len(BODY))
        self.assertTrue(any(m[2] == 'N/A' and int(m[1]) > 0 and m[5] == 'N/A' for m in self.metrics))

    def test_empty_object_no_division_by_zero(self):
        self.run_stream('/empty')
        self.assertIn('Bytes: 0/0 | Progress: 100.0% | Speed: 0.0 B/s | ETA: 0.0s', self.text)
        self.assertEqual(int(self.stats[-1][1]), 1)
        self.assertEqual(int(self.stats[-1][2]), 0)
        self.assertNotRegex(self.text.lower(), r'\b(?:nan|inf)\b')

    def test_connecting_and_zero_speed_eta_na(self):
        self.run_stream('/idle')
        self.assertIn('[Connecting]', self.text)
        self.assertIn('Speed: 0.0 B/s | ETA: N/A', self.text)
        self.assertTrue(any(int(s[6]) == 1 and int(s[3]) == 0 for s in self.stats))

    def test_truncated_root_is_not_completed(self):
        self.run_stream('/truncated', expected=1)
        final = self.stats[-1]
        self.assertEqual([int(final[n]) for n in [1, 2, 3, 6, 8]], [0, 0, 2000, 0, 1])
        self.assertEqual(final[10], 'Failed')
        self.assertIn('[Failed]', self.text)
        self.assertIn('Progress: 20.0%', self.text)

    def test_live_overall_counts_capacity_and_elapsed(self):
        self.run_stream('/site', depth=1)
        self.assertTrue(any(int(s[1]) == 2 and int(s[6]) == 1 and int(s[3]) > int(s[2]) for s in self.stats), self.text)
        elapsed = [float(s[4]) for s in self.stats]
        received = [int(s[3]) for s in self.stats]
        self.assertEqual(elapsed, sorted(elapsed))
        self.assertEqual(received, sorted(received))
        self.assertGreater(elapsed[-1], .8)
        final = self.stats[-1]
        self.assertEqual(int(final[1]), 3)
        self.assertEqual(int(final[3]), len(SITE) + len(PNG) + len(BODY))
        self.assertEqual(int(final[6]), 0)
        self.assertEqual(int(final[7]), 0)
        self.assertEqual(final[10], 'Completed')
        self.assertIn('Saved bytes: ' + final[2], self.text)
        files = [p for p in self.output.rglob('*') if p.is_file() and p.name != '.download_state.txt' and '.download_sources' not in p.parts]
        self.assertEqual(sum(p.stat().st_size for p in files), int(final[2]))

    def test_aliases_do_not_double_count(self):
        self.run_stream('/aliases')
        final = self.stats[-1]
        self.assertEqual(int(final[1]), 2)
        self.assertEqual(int(final[3]), len(b'<img src="/a"><img src="/b"><img src="/slow">') + len(BODY))
        self.assertEqual(int(final[7]), 0)
        self.assertIn('[Reused]', self.text)
        self.assertEqual(Counter(self.server.requests), Counter(['/aliases', '/a', '/b', '/slow']))

    def test_failed_child_traffic_is_not_saved_capacity(self):
        self.run_stream('/failure-site', expected=1)
        final = self.stats[-1]
        self.assertEqual(int(final[1]), 2)
        self.assertEqual(int(final[8]), 1)
        self.assertEqual(int(final[3]), len(b'<img src="/truncated"><img src="/icon.png">') + 2000 + len(PNG))
        self.assertEqual(final[10], 'Completed with errors')

    def test_skipped_object_has_explicit_status(self):
        self.run_stream('/excluded')
        self.assertIn('[Skipped]', self.text)
        self.assertIn('external host disabled', self.text)
        self.assertEqual(int(self.stats[-1][9]), 1)
        self.assertEqual(self.server.requests, ['/excluded'])

    def test_interactive_defaults_get_depth_zero_and_progress(self):
        data = (self.base + '/empty\n' + str(self.output) + '\n\n\n\n\n\n\n').encode()
        process = subprocess.run([str(EXE)], input=data, capture_output=True, timeout=8)
        self.assertEqual(process.returncode, 0, process.stderr)
        text = process.stdout.decode('utf-8')
        page = Path(re.search(r'^Saved: (.+)$', text, re.M)[1])
        self.assertEqual(page.parent.parent, self.output)
        self.assertFalse((self.output / 'depth_0').exists())
        self.assertIn('OVERALL files=1', text)
        self.assertIn('Progress: 100.0%', text)

    def test_actual_windows_console(self):
        process = subprocess.run([sys.executable, str(ROOT / 'tests/check_progress_console.py')],
                                 capture_output=True, timeout=18)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertIn(b'PASS: live ANSI frame', process.stdout)


if __name__ == '__main__':
    unittest.main(verbosity=2)
