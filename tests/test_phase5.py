"""Manifest/resume/restart acceptance tests with request-log verification."""
from collections import Counter
from pathlib import Path
import ctypes
import os
import re
import signal
import socketserver
import subprocess
import tempfile
import threading
import time
import unittest

from test_phase1 import EXE, PNG, ROOT, Server, response
from test_phase2 import Elements, product_files


class Fixture(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(5)
        packet = b''
        try:
            while b'\r\n\r\n' not in packet:
                part = self.request.recv(4096)
                if not part: return
                packet += part
            target = packet.split(b' ', 2)[1].decode()
            with self.server.lock:
                self.server.requests.append(target)
            if target == '/slow':
                self.request.sendall(b'HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: 50000\r\n\r\n')
                for _ in range(50):
                    self.request.sendall(b'x' * 1000)
                    time.sleep(self.server.delay)
            else:
                self.request.sendall(self.server.responses.get(target, b'HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n'))
        except OSError:
            pass


class Phase5(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = Server(('127.0.0.1', 0), Fixture)
        cls.server.lock = threading.Lock()
        cls.server.responses = {}
        cls.server.requests = []
        cls.server.delay = 0
        cls.worker = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.worker.start()
        cls.base = 'http://127.0.0.1:' + str(cls.server.server_address[1])
        cls.build = tempfile.TemporaryDirectory(prefix='wd-state-test-')
        cls.state_exe = Path(cls.build.name) / 'test_state.exe'
        p = subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Wpedantic', '-I'+str(ROOT/'include'),
                            str(ROOT/'tests/test_state.cpp'), str(ROOT/'src/state.cpp'), str(ROOT/'src/storage.cpp'),
                            str(ROOT/'src/parser.cpp'), '-o', str(cls.state_exe), '-municode', '-static', '-lws2_32'],
                           capture_output=True, timeout=45)
        if p.returncode: raise RuntimeError(p.stderr.decode('utf-8', 'replace'))

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown(); cls.server.server_close(); cls.worker.join()
        cls.build.cleanup()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='wd5-')
        self.addCleanup(self.temp.cleanup)
        self.output = Path(self.temp.name) / '中文 space'
        self.server.delay = 0
        self.server.responses = {
            '/site': response(b'<img src="/fast.png"><a href="/one">one</a>', b'text/html'),
            '/one': response(b'<a href="/two">two</a><img src="/fast.png">', b'text/html'),
            '/two': response(b'<a href="/three">three</a>', b'text/html'),
            '/three': response(b'<img src="/last.png"><a href="/four">four</a>', b'text/html'),
            '/four': response(b'not reached', b'text/html'),
            '/fast.png': response(PNG, b'image/png'), '/last.png': response(PNG, b'image/png'),
            '/stop-site': response(b'<img src="/fast.png"><a href="/slow">slow</a>', b'text/html'),
            '/alias-site': response(b'<img src="/alias"><img src="/fast.png">', b'text/html'),
            '/alias': b'HTTP/1.1 302 Found\r\nLocation: /fast.png\r\n\r\n',
            '/escape-text': response(b'<p>quote " backslash \\ newline\n NUL\0</p><img src="/fast.png">', b'text/html'),
        }
        self.clear_log()

    @property
    def state(self): return self.output / '.download_state.txt'

    def clear_log(self):
        with self.server.lock: self.server.requests.clear()

    def modify_state(self, data):
        # Windows 隱藏檔不可用 CREATE_ALWAYS 開啟，改用既有 handle 修改測試資料。
        with self.state.open('r+b') as file:
            file.write(data); file.truncate()

    def run_task(self, target='/site', depth=None, flags=(), expected=0, data=None):
        args = [str(EXE), self.base + target, str(self.output)]
        if depth is not None: args += ['--depth', str(depth)]
        process = subprocess.run(args + list(flags), input=data, capture_output=True, timeout=15)
        text = process.stdout.decode('utf-8').replace('\r\n', '\n')
        self.assertEqual(process.returncode, expected, (text, process.stderr))
        self.assertFalse(list(self.output.rglob('*.part')))
        self.assertFalse(list(self.output.glob('.download_state.*.tmp')))
        self.assertFalse((self.output / '.download_lock').exists())
        self.last = process
        if expected == 0:
            self.assertTrue(self.state.is_file())
            self.root = Path(re.search(r'^Saved: (.+)$', text, re.M)[1])
        return text

    def assert_log(self, expected):
        self.assertEqual(Counter(self.server.requests), Counter(expected), self.server.requests)

    def stop_download(self, force=False):
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.GetConsoleWindow.restype = ctypes.c_void_p
        allocated = False
        if kernel.GetConsoleCP() == 0:
            if not kernel.AllocConsole(): self.fail('Cannot allocate console for cancellation test.')
            allocated = True
            user = ctypes.WinDLL('user32'); user.ShowWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
            user.ShowWindow(kernel.GetConsoleWindow(), 0)
        self.server.delay = .08
        process = subprocess.Popen([str(EXE), self.base + '/stop-site', str(self.output), '--depth', '1'],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
        try:
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline:
                parts = list(self.output.rglob('*.part'))
                if self.state.exists() and any(p.stat().st_size >= 1000 for p in parts): break
                if process.poll() is not None: break
                time.sleep(.02)
            self.assertIsNone(process.poll(), process.communicate() if process.poll() is not None else '')
            self.assertTrue(list(self.output.rglob('*.part')))
            if force: process.kill()
            else: process.send_signal(signal.CTRL_BREAK_EVENT)
            stdout, stderr = process.communicate(timeout=5)
            if not force:
                self.assertEqual(process.returncode, 2, (stdout, stderr))
                self.assertFalse(list(self.output.rglob('*.part')))
            else: self.assertTrue(list(self.output.rglob('*.part')))
            self.assertTrue(self.state.is_file())
            self.assertFalse((self.output / '.download_lock').exists())
        finally:
            if process.poll() is None: process.kill()
            process.communicate()
            if allocated: kernel.FreeConsole()
        self.server.delay = 0

    def test_depth_three_and_boundary(self):
        self.run_task(depth=3)
        self.assert_log(['/site', '/fast.png', '/one', '/two', '/three', '/last.png'])
        self.assertTrue((self.output / 'depth_3').is_dir())
        self.assertFalse((self.output / 'depth_4').exists())
        self.assertFalse((self.output / 'depth_0').exists())
        self.assertEqual(len(product_files(self.output)), 6)

    def test_complete_resume_sends_no_requests(self):
        self.run_task(depth=3)
        original = self.root.read_bytes()
        self.clear_log()
        text = self.run_task(flags=['--resume'])
        self.assert_log([])
        self.assertEqual(self.root.read_bytes(), original)
        self.assertIn('Completed files: 6', text)
        self.assertIn('Received bytes: 0', text)
        self.assertIn('Restored (no HTTP request)', text)

    def test_ctrl_break_resume_skips_completed_objects(self):
        self.stop_download()
        self.clear_log()
        self.run_task('/stop-site', flags=['--resume'])
        self.assert_log(['/slow'])
        self.assertEqual(len(product_files(self.output)), 3)

    def test_force_termination_recovers_owned_part(self):
        self.stop_download(force=True)
        self.clear_log()
        self.run_task('/stop-site', flags=['--resume'])
        self.assert_log(['/slow'])
        self.assertFalse(list(self.output.rglob('*.part')))

    def test_restart_downloads_everything_preserves_unrelated(self):
        self.run_task(depth=3)
        keep = self.output / 'notes.txt'; keep.write_text('do not delete')
        nested = self.root.parent / 'my_file.txt'; nested.write_text('keep nested file')
        self.clear_log()
        self.run_task(flags=['--restart'])
        self.assert_log(['/site', '/fast.png', '/one', '/two', '/three', '/last.png'])
        self.assertEqual(keep.read_text(), 'do not delete')
        self.assertEqual(nested.read_text(), 'keep nested file')

    def test_restart_after_stop_clears_previous_successes(self):
        self.stop_download()
        self.clear_log()
        self.run_task('/stop-site', flags=['--restart'])
        self.assert_log(['/stop-site', '/fast.png', '/slow'])

    def test_resume_missing_file_requests_only_missing_object(self):
        self.run_task(depth=3)
        missing = next(self.output.rglob('f_last~*.png')); missing.unlink()
        self.clear_log()
        self.run_task(flags=['--resume'])
        self.assert_log(['/last.png'])
        self.assertTrue(missing.is_file())

    def test_resume_uses_manifest_source_if_original_backup_missing(self):
        self.run_task(depth=1)
        for source in self.output.rglob('*.original'): source.unlink()
        self.clear_log()
        self.run_task(flags=['--resume'])
        self.assert_log([])

    def test_modified_file_is_preserved_on_resume_and_restart(self):
        self.run_task(depth=1)
        changed = next(self.output.rglob('f_fast~*.png')); changed.write_bytes(b'user edit')
        self.clear_log()
        for flag in ['--resume', '--restart']:
            self.run_task(flags=[flag], expected=1)
            self.assertEqual(changed.read_bytes(), b'user edit')
        self.assert_log([])

    def test_resume_rejects_depth_mismatch(self):
        self.run_task(depth=1); self.clear_log()
        self.run_task(depth=3, flags=['--resume'], expected=1)
        self.assertIn(b'Parameters differ', self.last.stderr)
        self.assert_log([])

    def test_restart_rejects_depth_mismatch_before_cleanup(self):
        self.run_task(depth=1); original = self.root.read_bytes(); self.clear_log()
        self.run_task(depth=3, flags=['--restart'], expected=1)
        self.assertEqual(self.root.read_bytes(), original)
        self.assert_log([])

    def test_resume_rejects_external_mismatch(self):
        self.run_task(depth=1); self.clear_log()
        self.run_task(flags=['--resume', '--external', 'yes'], expected=1)
        self.assert_log([])

    def test_wrong_url_does_not_modify_existing_task(self):
        self.run_task(depth=1); state = self.state.read_bytes(); self.clear_log()
        self.run_task('/different', flags=['--restart'], expected=1)
        self.assertEqual(self.state.read_bytes(), state)
        self.assert_log([])

    def test_no_manifest_resume_does_not_touch_unrelated_file(self):
        self.output.mkdir(); keep = self.output / 'notes.txt'; keep.write_text('keep')
        self.run_task(flags=['--resume'], expected=1)
        self.assertEqual(keep.read_text(), 'keep')
        self.assertFalse(self.state.exists()); self.assert_log([])

    def test_no_manifest_restart_does_not_clear_directory(self):
        self.output.mkdir(); keep = self.output / 'notes.txt'; keep.write_text('keep')
        self.run_task(flags=['--restart'], expected=1)
        self.assertEqual(keep.read_text(), 'keep'); self.assert_log([])

    def test_existing_state_prompts_resume(self):
        self.run_task(depth=1); self.clear_log()
        text = self.run_task(data=b'resume\n')
        self.assertIn('Enter resume or restart', text); self.assert_log([])

    def test_existing_state_prompts_restart(self):
        self.run_task(depth=1); self.clear_log()
        self.run_task(data=b'restart\n')
        self.assert_log(['/site', '/fast.png', '/one'])

    def test_interactive_resume_restores_omitted_options(self):
        self.run_task(depth=3); self.clear_log()
        data = (self.base+'/site\n'+str(self.output)+'\n\n\n\n\n\n\nresume\n').encode()
        p = subprocess.run([str(EXE)], input=data, capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn(b'Completed files: 6', p.stdout)
        self.assertIn(b'Received bytes: 0', p.stdout)
        self.assert_log([])

    def test_invalid_prompt_does_not_delete_files(self):
        self.run_task(depth=1); original = self.root.read_bytes(); self.clear_log()
        self.run_task(data=b'yes\n', expected=1)
        self.assertEqual(self.root.read_bytes(), original); self.assert_log([])

    def test_corrupt_state_is_rejected_without_cleanup(self):
        self.run_task(depth=1); original = self.root.read_bytes(); self.modify_state(b'broken state')
        self.clear_log(); self.run_task(flags=['--restart'], expected=1)
        self.assertEqual(self.root.read_bytes(), original); self.assert_log([])

    def test_path_traversal_manifest_is_rejected(self):
        self.run_task(depth=1)
        relative = self.root.relative_to(self.output).as_posix()
        text = self.state.read_text(encoding='utf-8')
        self.assertIn('"' + relative + '"', text)
        self.modify_state(text.replace('"' + relative + '"', '"../victim.txt"', 1).encode('utf-8'))
        victim = Path(self.temp.name) / 'victim.txt'; victim.write_text('outside')
        self.clear_log(); self.run_task(flags=['--restart'], expected=1)
        self.assertEqual(victim.read_text(), 'outside'); self.assert_log([])

    def test_aliases_restored_without_requests_or_double_count(self):
        self.run_task('/alias-site', 0); self.clear_log()
        text = self.run_task('/alias-site', flags=['--resume'])
        self.assert_log([]); self.assertIn('Completed files: 2', text); self.assertIn('Received bytes: 0', text)

    def test_quoted_newline_nul_source_round_trip(self):
        self.run_task('/escape-text', 0); original = self.root.read_bytes(); self.clear_log()
        self.run_task('/escape-text', flags=['--resume'])
        self.assertEqual(self.root.read_bytes(), original); self.assert_log([])

    def test_manifest_created_atomically_no_temp_files(self):
        self.run_task(depth=3)
        state = self.state.read_text(encoding='utf-8')
        self.assertTrue(state.startswith('WEBSITE_DOWNLOADER_STATE 2\n'))
        self.assertTrue(state.endswith('END\n'))
        self.assertFalse(list(self.output.glob('.download_state.*.tmp')))

    def test_mutually_exclusive_modes_rejected(self):
        self.run_task(flags=['--resume', '--restart'], expected=1)
        self.assertIn(b'mutually exclusive', self.last.stderr); self.assert_log([])

    def test_managed_directory_junction_is_rejected(self):
        self.run_task(depth=1)
        host = self.root.parent; moved = self.output / 'detached'
        host.rename(moved)
        outside = Path(self.temp.name) / 'outside'; outside.mkdir()
        keep = outside / 'notes.txt'; keep.write_text('outside')
        p = subprocess.run(['cmd', '/c', 'mklink', '/J', str(host), str(outside)], capture_output=True)
        self.assertEqual(p.returncode, 0, p.stderr)
        try:
            self.clear_log(); self.run_task(flags=['--restart'], expected=1)
            self.assertIn(b'reparse point', self.last.stderr)
            self.assertEqual(keep.read_text(), 'outside'); self.assert_log([])
        finally: host.rmdir()

    def test_failed_child_is_retried_without_redownloading_successes(self):
        self.server.responses['/retry'] = response(b'<img src="/missing"><img src="/fast.png">', b'text/html')
        self.run_task('/retry', 0, expected=1)
        self.server.responses['/missing'] = response(PNG, b'image/png')
        self.clear_log(); self.run_task('/retry', flags=['--resume'])
        self.assert_log(['/missing'])
        for value in Elements(self.root.read_text()).values('img', 'src'):
            self.assertTrue((self.root.parent / value).is_file())
        self.clear_log(); self.run_task('/retry', flags=['--resume']); self.assert_log([])

    def test_rename_before_checkpoint_recovers_without_request(self):
        self.run_task(depth=1)
        p = subprocess.run([str(self.state_exe), self.base+'/site', str(self.output), 'rename'], capture_output=True, timeout=8)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.clear_log(); self.run_task(flags=['--resume']); self.assert_log([])

    def test_interrupted_restart_finishes_cleanup_on_next_resume(self):
        self.run_task(depth=1)
        p = subprocess.run([str(self.state_exe), self.base+'/site', str(self.output), 'restart'], capture_output=True, timeout=8)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.clear_log(); self.run_task(flags=['--resume'])
        self.assert_log(['/site', '/fast.png', '/one'])

    def test_concurrent_process_cannot_modify_same_task(self):
        self.server.delay = .03
        process = subprocess.Popen([str(EXE), self.base+'/slow', str(self.output)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic()+6
            while time.monotonic()<deadline and not list(self.output.rglob('*.part')) and process.poll() is None:
                time.sleep(.02)
            self.assertTrue(list(self.output.rglob('*.part')))
            other = subprocess.run([str(EXE), self.base+'/slow', str(self.output), '--resume'], capture_output=True, timeout=5)
            self.assertEqual(other.returncode, 1)
            self.assertIn(b'Cannot lock', other.stderr)
            stdout, stderr = process.communicate(timeout=8)
            self.assertEqual(process.returncode, 0, (stdout, stderr))
        finally:
            if process.poll() is None: process.kill()
            process.communicate()


if __name__ == '__main__':
    unittest.main(verbosity=2)
