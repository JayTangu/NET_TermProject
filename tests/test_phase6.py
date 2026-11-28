"""Stage 6 acceptance: concurrency, redirect sharing, filtering and persistent recovery."""
from collections import Counter
from pathlib import Path
import ctypes
import re
import signal
import socketserver
import subprocess
import tempfile
import threading
import time
import unittest

from test_phase1 import EXE, Server, response
from test_phase2 import product_files


def chunked(body, mime=b'image/jpeg'):
    return (b'HTTP/1.1 200 OK\r\nContent-Type: ' + mime + b'\r\nTransfer-Encoding: chunked\r\n\r\n'
            + (hex(len(body))[2:].encode() + b'\r\n' + body + b'\r\n' if body else b'') + b'0\r\n\r\n')


class Fixture(socketserver.BaseRequestHandler):
    def handle(self):
        active = False
        try:
            packet = b''
            self.request.settimeout(5)
            while b'\r\n\r\n' not in packet:
                part = self.request.recv(4096)
                if not part: return
                packet += part
            target = packet.split(b' ', 2)[1].decode()
            with self.server.lock:
                self.server.requests.append(target)
                route = self.server.responses.get(target, b'HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n')
                slow = target in self.server.slow
                if slow:
                    self.server.active += 1
                    self.server.peak = max(self.server.peak, self.server.active)
                    active = True
            if target in self.server.synchronize:
                self.server.barrier.wait(timeout=4)
            if slow:
                self.request.sendall(route[:-1])
                time.sleep(self.server.delay)
                # Count outstanding response bodies, rather than handler cleanup after the client finishes.
                with self.server.lock:
                    self.server.active -= 1
                    active = False
                self.request.sendall(route[-1:])
            else:
                self.request.sendall(route)
        except (OSError, threading.BrokenBarrierError):
            pass
        finally:
            if active:
                with self.server.lock: self.server.active -= 1


class Phase6(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = Server(('127.0.0.1', 0), Fixture)
        cls.server.lock = threading.Lock()
        cls.server.requests = []
        cls.server.responses = {}
        cls.server.slow = set()
        cls.server.synchronize = set()
        cls.server.active = cls.server.peak = 0
        cls.server.delay = .12
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = 'http://127.0.0.1:' + str(cls.server.server_address[1])

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown(); cls.server.server_close(); cls.thread.join()

    def setUp(self):
        deadline = time.monotonic() + 4
        while self.server.active and time.monotonic() < deadline: time.sleep(.02)
        self.temp = tempfile.TemporaryDirectory(prefix='wd6-')
        self.addCleanup(self.temp.cleanup)
        self.output = Path(self.temp.name) / '中文 output'
        self.server.responses = {}
        self.server.slow = set()
        self.server.synchronize = set()
        self.server.active = self.server.peak = 0
        self.server.delay = .12
        self.clear_log()

    def clear_log(self):
        with self.server.lock: self.server.requests.clear()

    def put(self, target, body, mime=b'image/jpeg', framing='length'):
        if framing == 'chunked': packet = chunked(body, mime)
        elif framing == 'close': packet = b'HTTP/1.1 200 OK\r\nContent-Type: '+mime+b'\r\n\r\n'+body
        else: packet = response(body, mime)
        self.server.responses[target] = packet

    def page(self, links, target='/', pages=()):
        self.put(target, (''.join('<img src="'+x+'">' for x in links)
                         + ''.join('<a href="'+x+'">page</a>' for x in pages)).encode(), b'text/html')

    def redirect(self, source, target):
        self.server.responses[source] = b'HTTP/1.1 302 Found\r\nLocation: '+target.encode()+b'\r\n\r\n'

    def run_task(self, *flags, target='/', expected=0, data=None):
        args = [str(EXE), self.base+target, str(self.output)] if data is None else [str(EXE)]
        self.process = subprocess.run(args+list(flags), input=data, capture_output=True, timeout=15)
        self.text = self.process.stdout.decode('utf-8').replace('\r\n', '\n')
        self.assertEqual(self.process.returncode, expected, (self.text, self.process.stderr))
        self.assertFalse(list(self.output.rglob('*.part')))
        self.assertFalse(list(self.output.glob('.download_state.*.tmp')))
        self.assertFalse((self.output/'.download_lock').exists())
        return self.text

    def bodies(self): return sorted(p.read_bytes() for p in product_files(self.output))

    def log(self):
        with self.server.lock: return Counter(self.server.requests)

    def concurrency(self, count):
        links = ['/slow'+str(i) for i in range(8)]
        self.page(links)
        for i, link in enumerate(links): self.put(link, bytes([i])*2000)
        self.server.slow = set(links)
        self.run_task('--threads', str(count))
        self.assertEqual(self.server.peak, count)
        self.assertEqual(self.log(), Counter(['/']+links))
        self.assertIn('Completed files: 9', self.text)
        self.assertEqual(len(product_files(self.output)), 9)
        active = [int(n) for n in re.findall(r' active=(\d+)', self.text)]
        self.assertTrue(active); self.assertLessEqual(max(active), count)
        self.assertIn('active=0 pending=0', self.text)

    def test_threads_one(self): self.concurrency(1)
    def test_threads_two(self): self.concurrency(2)
    def test_threads_four(self): self.concurrency(4)

    def test_queue_waits_for_new_resources(self):
        self.page(['/delayed.css'])
        self.put('/delayed.css', b'@import "/next.css";', b'text/css')
        self.put('/next.css', b'body{background:url(/last.jpg)}', b'text/css')
        self.put('/last.jpg', b'last')
        self.server.slow = {'/delayed.css', '/next.css'}
        self.run_task('--threads', '4')
        self.assertEqual(self.log(), Counter(['/', '/delayed.css', '/next.css', '/last.jpg']))
        self.assertIn('Completed files: 4', self.text)

    def test_same_target_redirects_shared_in_flight(self):
        self.page(['/alias'+str(i) for i in range(6)]+['/target.jpg'])
        for i in range(6): self.redirect('/alias'+str(i), '/target.jpg')
        self.put('/target.jpg', b'target')
        self.server.slow = {'/target.jpg'}
        self.run_task('--threads', '4')
        self.assertEqual(self.log()['/target.jpg'], 1)
        self.assertEqual(len(product_files(self.output)), 2)
        self.assertIn('Completed files: 2', self.text)
        self.clear_log(); self.run_task('--resume')
        self.assertFalse(self.log()); self.assertIn('Received bytes: 0', self.text)

    def test_redirect_prefix_transfers_waiters(self):
        self.page(['/a', '/b', '/c', '/target.jpg'])
        self.redirect('/a', '/b'); self.redirect('/b', '/c'); self.redirect('/c', '/target.jpg')
        self.put('/target.jpg', b'target'); self.server.slow = {'/target.jpg'}
        self.run_task('--threads', '4')
        self.assertTrue(all(n == 1 for n in self.log().values()))
        self.assertIn('Completed files: 2', self.text)
        self.assertIn('active=0 pending=0', self.text)

    def test_cross_worker_redirect_cycle_terminates(self):
        self.page(['/a', '/b'])
        self.redirect('/a', '/b'); self.redirect('/b', '/a')
        self.server.synchronize = {'/a', '/b'}; self.server.barrier = threading.Barrier(2)
        self.run_task('--threads', '2', expected=1)
        self.assertEqual(self.log(), Counter(['/', '/a', '/b']))
        self.assertIn('Redirect cycle across workers', self.process.stderr.decode())
        self.assertIn('active=0 pending=0', self.text)

    def test_shared_redirect_failure_marks_waiters(self):
        self.page(['/a', '/b', '/bad'])
        self.redirect('/a', '/bad'); self.redirect('/b', '/bad')
        self.server.responses['/bad'] = b'HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n'
        self.server.slow = {'/bad'}
        self.run_task('--threads', '4', expected=1)
        self.assertEqual(self.log()['/bad'], 1)
        self.assertIn('active=0 pending=0', self.text)

    def test_bfs_depth_minimum_and_cross_layer_rewrite(self):
        self.page(['/slow.css'], pages=['/one'])
        self.put('/slow.css', b'@import "/shared";', b'text/css')
        self.page(['/same.jpg'], '/shared', pages=['/two'])
        self.page(['/same.jpg'], '/one', pages=['/shared'])
        self.page([], '/two', pages=['/three'])
        self.page([], '/three'); self.put('/same.jpg', b'same')
        self.server.slow = {'/slow.css'}
        self.run_task('--threads', '4', '--depth', '1')
        self.assertTrue(all(n == 1 for n in self.log().values()))
        self.assertEqual(self.log()['/two'], 1); self.assertNotIn('/three', self.log())
        self.assertFalse((self.output/'depth_0').exists()); self.assertFalse((self.output/'depth_2').exists())
        self.assertTrue(next(self.output.rglob('f_shared~*.html')).is_relative_to(self.output/next(p.name for p in self.output.iterdir() if p.name.startswith('h_'))))
        root = Path(re.search(r'^Saved: (.+)$', self.text, re.M)[1])
        self.assertIn('depth_1/', root.read_text())

    def test_jpg_only_keeps_discovery_through_css_and_pages(self):
        self.page(['/style.css', '/a.jpg', '/b.png'], pages=['/one'])
        self.put('/style.css', b'@import "/import.css";', b'text/css')
        self.put('/import.css', b'body{background:url(/css.jpeg)}', b'text/css')
        self.page(['/page.jpg'], '/one')
        for link in ['/a.jpg', '/css.jpeg', '/page.jpg']: self.put(link, link.encode())
        self.put('/b.png', b'png', b'image/png')
        self.run_task('--threads', '4', '--depth', '1', '--type', 'JpEg')
        self.assertEqual(self.bodies(), sorted(x.encode() for x in ['/a.jpg', '/css.jpeg', '/page.jpg']))
        self.assertIn('Completed files: 3', self.text)
        self.assertIn('Entry object excluded by filters', self.text)
        self.assertFalse(list(self.output.rglob('*.original')))
        self.assertTrue(next(self.output.rglob('f_page~*.jpg')).is_relative_to(self.output/'depth_1'))

    def test_mime_primary_extension_fallback_and_extensionless(self):
        self.page(['/fake.jpg', '/actual.png', '/generic.JPEG', '/without-extension'])
        self.put('/fake.jpg', b'png', b'image/png')
        self.put('/actual.png', b'jpeg mime')
        self.put('/generic.JPEG', b'jpeg ext', b'application/octet-stream')
        self.put('/without-extension', b'jpeg no ext', b'Image/JPEG; charset=binary')
        self.run_task('--type', '.JPG', '--threads', '4')
        self.assertEqual(self.bodies(), sorted([b'jpeg mime', b'jpeg ext', b'jpeg no ext']))

    def size_boundary(self, framing, minimum=True):
        links = ['/low.jpg', '/equal.jpg', '/high.jpg']
        self.page(links)
        for link, n in zip(links, [102399, 102400, 102401]): self.put(link, b'x'*n, framing=framing)
        self.run_task('--threads', '4', '--type', 'jpg', '--min-size' if minimum else '--max-size', '100KB')
        self.assertEqual(sorted(map(len, self.bodies())), [102401] if minimum else [102399, 102400])

    def test_min_size_length_strict_boundary(self): self.size_boundary('length')
    def test_min_size_chunked_strict_boundary(self): self.size_boundary('chunked')
    def test_min_size_close_strict_boundary(self): self.size_boundary('close')
    def test_max_size_length_inclusive_boundary(self): self.size_boundary('length', False)
    def test_max_size_chunked_inclusive_boundary(self): self.size_boundary('chunked', False)
    def test_max_size_close_inclusive_boundary(self): self.size_boundary('close', False)

    def test_type_and_min_max_apply_together(self):
        links = ['/small.jpg', '/good.jpg', '/large.jpg', '/good.png']
        self.page(links)
        for link, n in zip(links, [10, 20, 30, 20]): self.put(link, link.encode().ljust(n, b'x'), b'image/png' if link.endswith('png') else b'image/jpeg')
        self.run_task('--threads', '4', '--type', 'jpg', '--min-size', '10B', '--max-size', '20')
        self.assertEqual(self.bodies(), [b'/good.jpg'.ljust(20, b'x')])

    def test_known_size_binary_excluded_before_body(self):
        self.put('/large.jpg', b'x'*50000)
        self.run_task('--max-size', '10', target='/large.jpg')
        self.assertEqual(self.bodies(), [])
        self.assertIn('Received bytes: 0', self.text)
        self.assertIn('Completed files: 0', self.text)
        self.assertNotIn('Saved:', self.text)

    def test_unknown_size_binary_stops_when_over_maximum(self):
        self.put('/large.jpg', b'x'*1000000, framing='chunked')
        self.run_task('--max-size', '10', target='/large.jpg')
        self.assertEqual(self.bodies(), [])
        self.assertLess(int(re.search(r'Received bytes: (\d+)', self.text)[1]), 1000000)
        self.assertIn('excluded by size', self.text)

    def test_oversize_navigation_still_discovers_targets(self):
        self.put('/', b'x'*100000+b'<img src="/small.jpg">', b'text/html', 'chunked')
        self.put('/small.jpg', b'small')
        self.run_task('--max-size', '10', '--threads', '4')
        self.assertEqual(self.bodies(), [b'small'])
        self.assertEqual(self.log(), Counter(['/', '/small.jpg']))

    def test_zero_maximum_keeps_empty_binary(self):
        self.put('/empty.jpg', b'')
        self.run_task('--max-size', '0', target='/empty.jpg')
        self.assertEqual(self.bodies(), [b'']); self.assertIn('Completed files: 1', self.text)

    def test_zero_minimum_excludes_empty_binary(self):
        self.put('/empty.jpg', b'')
        self.run_task('--min-size', '0', target='/empty.jpg')
        self.assertEqual(self.bodies(), []); self.assertIn('Completed files: 0', self.text)

    def test_filtered_html_truncation_is_failure(self):
        self.server.responses['/'] = b'HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 100\r\n\r\nshort'
        self.run_task('--type', 'jpg', expected=1)
        self.assertEqual(self.bodies(), []); self.assertNotIn('Completed files:', self.text)

    def test_filtered_redirect_reuse_counts_exclusion_once(self):
        self.page(['/a', '/b', '/target.png'])
        self.redirect('/a', '/target.png'); self.redirect('/b', '/target.png')
        self.put('/target.png', b'png', b'image/png')
        self.server.slow = {'/target.png'}
        self.run_task('--threads', '4', '--type', 'jpg')
        self.assertEqual(self.log()['/target.png'], 1)
        self.assertIn('Completed files: 0', self.text)
        self.assertIn('Skipped objects: 2', self.text)
        self.clear_log(); self.run_task('--resume')
        self.assertFalse(self.log()); self.assertIn('Skipped objects: 2', self.text)

    def test_resume_filters_and_threads_loaded_no_requests(self):
        self.page(['/target.jpg']); self.put('/target.jpg', b'saved')
        self.run_task('--threads', '4', '--type', 'jpg', '--min-size', '1', '--max-size', '20')
        before = self.bodies(); self.clear_log()
        self.run_task('--resume')
        self.assertFalse(self.log()); self.assertEqual(self.bodies(), before)
        self.assertIn('Received bytes: 0', self.text)
        self.assertIn('Completed files: 1', self.text)

    def test_resume_missing_target_rediscovers_from_filtered_html(self):
        self.page(['/target.jpg']); self.put('/target.jpg', b'saved')
        self.run_task('--threads', '4', '--type', 'jpg')
        product_files(self.output)[0].unlink(); self.clear_log()
        self.run_task('--resume')
        self.assertEqual(self.log(), Counter(['/target.jpg']))
        self.assertEqual(self.bodies(), [b'saved'])

    def test_filter_parameter_conflict_preserves_files(self):
        self.page(['/target.jpg']); self.put('/target.jpg', b'saved')
        self.run_task('--threads', '4', '--type', 'jpg', '--min-size', '1', '--max-size', '20')
        before = self.bodies(); self.clear_log()
        for option in [('--threads', '2'), ('--type', 'png'), ('--min-size', '2'), ('--max-size', '21')]:
            self.run_task('--resume', *option, expected=1)
            self.assertIn(b'Parameters differ', self.process.stderr)
            self.assertEqual(self.bodies(), before)
        self.assertFalse(self.log())

    def test_restart_filters_preserves_unrelated_files(self):
        self.page(['/target.jpg']); self.put('/target.jpg', b'saved')
        self.run_task('--threads', '4', '--type', 'jpg')
        keep = self.output/'notes.txt'; keep.write_text('keep')
        self.clear_log(); self.run_task('--restart')
        self.assertEqual(self.log(), Counter(['/', '/target.jpg']))
        self.assertEqual(keep.read_text(), 'keep'); self.assertIn('Completed files: 1', self.text)

    def test_interactive_advanced_matches_cli(self):
        self.page(['/a.jpg', '/b.png']); self.put('/a.jpg', b'jpeg'); self.put('/b.png', b'png', b'image/png')
        data = (self.base+'/\n'+str(self.output)+'\n0\nno\n4\nJPG\n1B\n10B\n').encode()
        self.run_task(data=data)
        self.assertEqual(self.bodies(), [b'jpeg']); self.assertIn('Completed files: 1', self.text)

    def test_version_one_manifest_resume_compatible(self):
        self.page([]); self.run_task()
        state = self.output/'.download_state.txt'
        lines = state.read_text(encoding='utf-8').splitlines(keepends=True)
        lines[0] = 'WEBSITE_DOWNLOADER_STATE 1\n'; del lines[2]
        with state.open('r+b') as file:
            file.write(''.join(lines).encode()); file.truncate()
        self.clear_log(); self.run_task('--resume')
        self.assertFalse(self.log()); self.assertIn('Completed files: 1', self.text)

    def test_resume_restores_policy_skipped_statistics(self):
        self.page(['http://localhost:'+str(self.server.server_address[1])+'/external.jpg'])
        self.run_task('--threads', '4')
        self.assertIn('Skipped objects: 1', self.text)
        self.clear_log(); self.run_task('--resume')
        self.assertFalse(self.log())
        self.assertIn('Skipped objects: 1', self.text)
        self.assertIn('active=0 pending=0 errors=0 skipped=1', self.text)

    def test_three_worker_redirect_cycle_terminates(self):
        self.page(['/a', '/b', '/c'])
        self.redirect('/a', '/b'); self.redirect('/b', '/c'); self.redirect('/c', '/a')
        self.server.synchronize = {'/a', '/b', '/c'}; self.server.barrier = threading.Barrier(3)
        self.run_task('--threads', '4', expected=1)
        self.assertEqual(self.log(), Counter(['/', '/a', '/b', '/c']))
        self.assertIn('active=0 pending=0', self.text)

    def cancel_parallel(self, force=False):
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.GetConsoleWindow.restype = ctypes.c_void_p
        allocated = False
        if kernel.GetConsoleCP() == 0:
            self.assertTrue(kernel.AllocConsole()); allocated = True
            user = ctypes.WinDLL('user32'); user.ShowWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
            user.ShowWindow(kernel.GetConsoleWindow(), 0)
        self.page(['/done.jpg']+['/slow'+str(i)+'.jpg' for i in range(4)])
        self.put('/done.jpg', b'done')
        for i in range(4): self.put('/slow'+str(i)+'.jpg', b'x'*20000)
        self.server.slow = {'/slow'+str(i)+'.jpg' for i in range(4)}
        self.server.delay = 2
        process = subprocess.Popen([str(EXE), self.base+'/', str(self.output), '--threads', '4', '--type', 'jpg'],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
        try:
            deadline = time.monotonic()+8
            while time.monotonic() < deadline:
                if len(list(self.output.rglob('*.part'))) == 4 and any(p.stat().st_size > 0 for p in self.output.rglob('*.part')): break
                if process.poll() is not None: break
                time.sleep(.02)
            self.assertIsNone(process.poll())
            self.assertEqual(len(list(self.output.rglob('*.part'))), 4)
            if force: process.kill()
            else: process.send_signal(signal.CTRL_BREAK_EVENT)
            out, err = process.communicate(timeout=5)
            if not force:
                self.assertEqual(process.returncode, 2, (out, err))
                self.assertFalse(list(self.output.rglob('*.part')))
        finally:
            if process.poll() is None: process.kill()
            process.communicate()
            if allocated: kernel.FreeConsole()
        deadline = time.monotonic()+4
        while self.server.active and time.monotonic() < deadline: time.sleep(.02)
        self.server.delay = .04; self.clear_log()
        self.run_task('--resume')
        self.assertEqual(self.log(), Counter('/slow'+str(i)+'.jpg' for i in range(4)))
        self.assertIn('Completed files: 5', self.text)

    def test_ctrl_break_four_workers_resume(self): self.cancel_parallel()
    def test_force_kill_four_workers_resume(self): self.cancel_parallel(True)


def invalid_options(options):
    def test(self):
        self.run_task(*options, expected=1)
        self.assertFalse(self.log()); self.assertFalse(self.output.exists())
    return test


for name, options in {
    'threads_zero': ['--threads', '0'], 'threads_negative': ['--threads', '-1'],
    'threads_overflow': ['--threads', '2147483648'], 'threads_decimal': ['--threads', '1.5'],
    'threads_duplicate': ['--threads', '2', '--threads', '4'],
    'type_list': ['--type', 'jpg,png'], 'type_path': ['--type', '../jpg'],
    'size_negative': ['--min-size', '-1'], 'size_decimal': ['--min-size', '1.5KB'],
    'size_unit': ['--max-size', '1KiB'], 'size_overflow': ['--min-size', '18446744073709551616'],
    'size_unit_overflow': ['--max-size', '18446744073709551615KB'],
    'range_equal': ['--min-size', '10', '--max-size', '10'],
    'range_inverted': ['--min-size', '11', '--max-size', '10'],
    'missing_value': ['--type'],
}.items():
    setattr(Phase6, 'test_reject_'+name, invalid_options(options))


if __name__ == '__main__': unittest.main(verbosity=2)
