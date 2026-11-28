"""Stage 1 black-box tests. Python HTTP facilities are test fixtures only.

The C++ product uses Winsock2 and its own HTTP request/response implementation.
All downloads are placed in TemporaryDirectory; no remote website is required.
"""
from pathlib import Path
import ctypes
import hashlib
import os
import signal
import socket
import socketserver
import struct
import subprocess
import tempfile
import threading
import time
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / "downloader.exe"
HTML = b'<!doctype html><html><body>stage 1\x00binary-safe</body></html>'
# A complete 1x1 PNG, plus a binary fixture containing every possible byte.
PNG = bytes.fromhex(
    '89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489'
    '0000000b49444154789c6360000200000500017a5eab3f0000000049454e44ae426082')
BINARY = bytes(range(256)) * 1024


def response(body, mime=b'application/octet-stream'):
    return (b'HTTP/1.1 200 OK\r\nContent-Type: ' + mime + b'\r\nContent-Length: '
            + str(len(body)).encode() + b'\r\n\r\n' + body)


class Fixture(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(5)
        request = b''
        try:
            while b'\r\n\r\n' not in request and len(request) <= 65536:
                data = self.request.recv(4096)
                if not data:
                    return
                request += data
            first = request.split(b'\r\n', 1)[0]
            target = first.split(b' ')[1].decode('ascii')
            with self.server.lock:
                self.server.requests.append(request)
            if target == '/slow':
                self.request.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 200000\r\n\r\n')
                for _ in range(200):
                    self.request.sendall(b'x' * 1000)
                    time.sleep(.1)
            elif target == '/stall':
                self.request.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nx')
                time.sleep(17)
            elif target == '/redirect-limit':
                self.request.sendall(b'HTTP/1.1 302 Found\r\nLocation: /limit/0\r\n\r\n')
            elif target.startswith('/limit/'):
                index = int(target.rsplit('/', 1)[1])
                self.request.sendall(b'HTTP/1.1 302 Found\r\nLocation: /limit/' + str(index + 1).encode() + b'\r\n\r\n')
            elif target == '/split':
                packet = response(BINARY)
                # header 逐 byte 分段，後面的 body 也分成不同長度。
                end = packet.index(b'\r\n\r\n') + 4
                for value in packet[:end]:
                    self.request.sendall(bytes([value]))
                    time.sleep(.001)
                for offset in range(end, len(packet), 997):
                    self.request.sendall(packet[offset:offset + 997])
            else:
                self.request.sendall(self.server.responses.get(target, response(HTML, b'text/html')))
        except (OSError, ValueError):
            pass  # client rejection/cancellation intentionally closes the connection


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


class Phase1(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = Server(('127.0.0.1', 0), Fixture)
        cls.server.requests = []
        cls.server.lock = threading.Lock()
        cls.server.responses = {
            '/image.png': response(PNG, b'image/png'),
            '/binary.jpg': response(BINARY, b'image/jpeg'),
            '/empty': response(b''),
            '/unknown': b'HTTP/1.0 200 OK\r\n\r\n' + BINARY,
            '/chunked': (b'HTTP/1.1 200 OK\r\nTransfer-Encoding: ChUnKeD\r\n\r\n'
                         b'3;foo=bar\r\na\x00b\r\n4\r\ncdef\r\n0\r\nX-Finish: yes\r\n\r\n'),
            '/interim': b'HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\n' + response(HTML),
            '/204': b'HTTP/1.1 204 No Content\r\n\r\n',
            '/mixed-case': b'HTTP/1.1 200 OK\r\ncOnTeNt-LeNgTh: 3\r\n\r\nabc',
            '/redirect': b'HTTP/1.1 302 Found\r\nLocation: sub/../image.png#tag\r\n\r\n',
            '/query-redirect': b'HTTP/1.1 301 Moved\r\nLocation: ?done=yes\r\n\r\n',
            '/cycle': b'HTTP/1.1 302 Found\r\nLocation: /cycle\r\n\r\n',
            '/external': b'HTTP/1.1 302 Found\r\nLocation: http://localhost/never\r\n\r\n',
            '/https': b'HTTP/1.1 302 Found\r\nLocation: https://127.0.0.1/\r\n\r\n',
            '/404': b'HTTP/1.1 404 Not Found\r\nContent-Length: 3\r\n\r\nbad',
            '/500': b'HTTP/1.1 500 Error\r\nContent-Length: 0\r\n\r\n',
            '/truncated': b'HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc',
            '/short-header': b'HTTP/1.1 200 OK\r\nContent-Len',
            '/short-chunk': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nabc',
            '/missing-zero': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n',
            '/bad-chunk': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nZ\r\n',
            '/bad-chunk-end': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabcXX0\r\n\r\n',
            '/bad-trailer': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nContent-Length: 0\r\n\r\n',
            '/ambiguous': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 0\r\n\r\n0\r\n\r\n',
            '/duplicate-length': b'HTTP/1.1 200 OK\r\nContent-Length: 1\r\ncontent-length: 1\r\n\r\na',
            '/negative-length': b'HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\n',
            '/overflow-length': b'HTTP/1.1 200 OK\r\nContent-Length: 18446744073709551616\r\n\r\n',
            '/bad-transfer': b'HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n',
            '/gzip': b'HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nzip',
            '/bad-header': b'HTTP/1.1 200 OK\r\nContent-Length : 0\r\n\r\n',
            '/folded-header': b'HTTP/1.1 200 OK\r\nX: x\r\n continued\r\n\r\n',
            '/bad-status': b'HTTP/2 200 OK\r\n\r\n',
            '/big-header': b'HTTP/1.1 200 OK\r\nX: ' + b'x' * 9000 + b'\r\n\r\n',
            '/many-headers': b'HTTP/1.1 200 OK\r\n' + b'X: xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\r\n' * 2000 + b'\r\n',
            '/101': b'HTTP/1.1 101 Switching Protocols\r\n\r\n',
            '/206': b'HTTP/1.1 206 Partial Content\r\nContent-Length: 1\r\n\r\nx',
            '/204-length': b'HTTP/1.1 204 No Content\r\nContent-Length: 1\r\n\r\nx',
            '/missing-location': b'HTTP/1.1 302 Found\r\n\r\n',
            '/too-many-interim': b'HTTP/1.1 100 Continue\r\n\r\n' * 12 + response(b''),
        }
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = 'http://127.0.0.1:' + str(cls.server.server_address[1])

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='wd1-')
        self.addCleanup(self.temp.cleanup)
        self.output = Path(self.temp.name) / 'out space 中文'

    def run_download(self, target='/', *, interactive=False, output=None, timeout=8):
        destination = output or self.output
        args = [str(EXE)] if interactive else [str(EXE), self.base + target, str(destination)]
        data = (self.base + target + '\n' + str(destination) + '\n\n\n\n\n\n\n').encode('utf-8') if interactive else None
        return subprocess.run(args, input=data, capture_output=True, timeout=timeout)

    def saved_files(self):
        return [p for p in self.output.rglob('*') if p.is_file() and p.name != '.download_state.txt'] if self.output.exists() else []

    def assert_download(self, target, expected):
        result = self.run_download(target)
        self.assertEqual(result.returncode, 0, result.stderr)
        files = self.saved_files()
        self.assertEqual(len(files), 1, files)
        self.assertFalse(files[0].name.endswith('.part'))
        self.assertEqual(hashlib.sha256(files[0].read_bytes()).digest(), hashlib.sha256(expected).digest())
        self.assertIn(('Saved bytes: ' + str(len(expected))).encode(), result.stdout)

    def test_html(self): self.assert_download('/', HTML)
    def test_png(self): self.assert_download('/image.png', PNG)
    def test_png_fixture_valid(self):
        self.assertEqual(PNG[:8], b'\x89PNG\r\n\x1a\n')
        offset = 8
        while offset < len(PNG):
            size = struct.unpack('>I', PNG[offset:offset + 4])[0]
            kind = PNG[offset + 4:offset + 8]
            payload = PNG[offset + 8:offset + 8 + size]
            crc = struct.unpack('>I', PNG[offset + 8 + size:offset + 12 + size])[0]
            self.assertEqual(zlib.crc32(kind + payload), crc)
            if kind == b'IDAT':
                self.assertEqual(zlib.decompress(payload), b'\0' * 5)
            offset += size + 12
        self.assertEqual(offset, len(PNG))
    def test_binary_jpg(self): self.assert_download('/binary.jpg', BINARY)
    def test_split_header_and_body(self): self.assert_download('/split', BINARY)
    def test_unknown_length(self): self.assert_download('/unknown', BINARY)
    def test_chunked(self): self.assert_download('/chunked', b'a\x00bcdef')
    def test_empty(self): self.assert_download('/empty', b'')
    def test_bodyless_204(self): self.assert_download('/204', b'')
    def test_mixed_case(self): self.assert_download('/mixed-case', b'abc')
    def test_interim(self): self.assert_download('/interim', HTML)
    def test_relative_redirect(self): self.assert_download('/redirect', PNG)
    def test_query_redirect(self): self.assert_download('/query-redirect', HTML)

    def test_interactive_ascii(self):
        output = Path(self.temp.name) / 'interactive output'
        result = self.run_download(interactive=True, output=output)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b'HTTP URL:', result.stdout)
        files = [p for p in output.rglob('*') if p.is_file() and p.name != '.download_state.txt']
        self.assertEqual(len(files), 1)
        self.assertEqual(files[0].read_bytes(), HTML)

    def test_interactive_unicode(self):
        result = self.run_download(interactive=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.saved_files()[0].read_bytes(), HTML)
        self.assertIn(str(self.output).encode('utf-8'), result.stdout)

    def test_request_format(self):
        with self.server.lock:
            self.server.requests.clear()
        self.assert_download('/request?a=1&b=2#fragment', HTML)
        with self.server.lock:
            request = self.server.requests[-1]
        expected = ('GET /request?a=1&b=2 HTTP/1.1\r\nHost: 127.0.0.1:'
                    + str(self.server.server_address[1])
                    + '\r\nConnection: close\r\nAccept-Encoding: identity\r\n\r\n').encode()
        self.assertEqual(request, expected)

    def test_existing_file_is_preserved(self):
        self.assert_download('/image.png', PNG)
        original = self.saved_files()[0]
        original.write_bytes(b'unrelated existing data')
        result = subprocess.run([str(EXE), self.base + '/image.png', str(self.output), '--resume'], capture_output=True, timeout=5)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(original.read_bytes(), b'unrelated existing data')
        self.assertEqual(self.saved_files(), [original])

    def test_query_case_directory_collisions(self):
        targets = ['/Photo.JPG?x=1', '/photo.jpg?x=1', '/photo.jpg?x=2', '/folder/',
                   '/folder/index.html', '/folder', '/CON', '/NUL.txt', '/a%3Ab.jpg', '/%2e%2e/escape.jpg',
                   '/A/item', '/a/item', '/a//item']
        self.server.responses['/collision-fixture'] = response(''.join('<img src="'+t+'">' for t in targets).encode(), b'text/html')
        for target in targets:
            self.server.responses[target] = response(PNG, b'image/png')
        result = self.run_download('/collision-fixture')
        self.assertEqual(result.returncode, 0, result.stderr)
        files = [p for p in self.saved_files() if '.download_sources' not in p.parts]
        self.assertEqual(len(files), len(targets) + 1)
        for path in self.saved_files():
            self.assertTrue(path.resolve().is_relative_to(self.output.resolve()))

    def test_not_writable_directory_component(self):
        self.output.write_bytes(b'keep')
        result = self.run_download('/')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.output.read_bytes(), b'keep')

    def test_reparse_point(self):
        outside = Path(self.temp.name) / 'outside'
        outside.mkdir()
        # mklink /J 僅用於建立測試 fixture；不使用 shell 刪除或搬移任何路徑。
        result = subprocess.run(['cmd', '/c', 'mklink', '/J', str(self.output), str(outside)], capture_output=True)
        if result.returncode != 0:
            self.skipTest('Cannot create directory junction in this environment.')
        try:
            result = self.run_download('/')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b'reparse point', result.stderr)
            self.assertEqual(list(outside.iterdir()), [])
        finally:
            self.output.rmdir()  # 只移除 junction 本身。

    def test_connection_failure(self):
        with socket.socket() as unused:
            unused.bind(('127.0.0.1', 0))
            port = unused.getsockname()[1]
            # bound but not listening: no other fixture can take this port
            result = subprocess.run([str(EXE), f'http://127.0.0.1:{port}/', str(self.output)], capture_output=True, timeout=12)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.saved_files(), [])

    def test_receive_timeout(self):
        start = time.monotonic()
        result = self.run_download('/stall', timeout=20)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b'timeout', result.stderr)
        self.assertLess(time.monotonic() - start, 19)
        self.assertEqual(self.saved_files(), [])

    def test_cancel_removes_part(self):
        if os.name != 'nt':
            self.skipTest('Windows console cancellation test.')
        # 為 CTRL_BREAK_EVENT 確保測試 runner 與 child 共用 console。
        kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
        allocated = False
        if kernel32.GetConsoleCP() == 0:
            allocated = bool(kernel32.AllocConsole())
            if not allocated:
                self.skipTest('No console available for CTRL_BREAK_EVENT.')
            window = kernel32.GetConsoleWindow()
            ctypes.windll.user32.ShowWindow(window, 0)
        process = subprocess.Popen([str(EXE), self.base + '/slow', str(self.output)],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
        try:
            deadline = time.monotonic() + 5
            while not list(self.output.rglob('*.part')) and process.poll() is None and time.monotonic() < deadline:
                time.sleep(.03)
            self.assertTrue(list(self.output.rglob('*.part')), 'Expected active partial download.')
            process.send_signal(signal.CTRL_BREAK_EVENT)
            stdout, stderr = process.communicate(timeout=4)
            self.assertEqual(process.returncode, 2, (stdout, stderr))
            self.assertEqual(self.saved_files(), [])
            self.assertRegex(stdout, rb'OVERALL files=0 saved=0B .* active=0 .* phase=Cancelled')
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate()
            if allocated:
                kernel32.FreeConsole()

    def test_invalid_arguments(self):
        for args in [['https://example.com/', str(self.output)], ['http://host/'],
                     [self.base, str(self.output), '--threads', '0'],
                     ['http://host:70000/', str(self.output)]]:
            with self.subTest(args=args):
                result = subprocess.run([str(EXE)] + args, capture_output=True, timeout=4)
                self.assertNotEqual(result.returncode, 0)
        result = subprocess.run([str(EXE), '--help'], capture_output=True, timeout=4)
        self.assertEqual(result.returncode, 0)
        self.assertIn(b'Website Downloader', result.stdout)

    def test_url_unit_binary(self):
        unit_exe = Path(self.temp.name) / 'test_url.exe'
        compile_result = subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Wpedantic',
                                         '-I' + str(ROOT / 'include'), str(ROOT / 'tests/test_url.cpp'),
                                         str(ROOT / 'src/parser.cpp'), '-o', str(unit_exe), '-static'],
                                        capture_output=True, timeout=30)
        self.assertEqual(compile_result.returncode, 0, compile_result.stderr)
        result = subprocess.run([str(unit_exe)], capture_output=True, timeout=4)
        self.assertEqual(result.returncode, 0, result.stderr)


# 每個異常回應各是一個獨立 test，確保不是只測成功範例。
def rejection_test(target):
    reasons = {
        'cycle': b'redirect cycle', 'external': b'External-host redirect blocked',
        'https': b'Only http://', '404': b'HTTP status 404', '500': b'HTTP status 500',
        'truncated': b'Truncated HTTP body', 'short-header': b'Truncated HTTP header',
        'short-chunk': b'Truncated HTTP body', 'missing-zero': b'Truncated HTTP header/chunk line',
        'bad-chunk': b'Invalid HTTP length', 'bad-chunk-end': b'Missing CRLF',
        'bad-trailer': b'Forbidden framing/representation', 'ambiguous': b'Ambiguous Transfer-Encoding',
        'duplicate-length': b'Ambiguous duplicate', 'negative-length': b'Invalid HTTP length',
        'overflow-length': b'overflowing HTTP length', 'bad-transfer': b'Unsupported Transfer-Encoding',
        'gzip': b'Unsupported Content-Encoding', 'bad-header': b'Invalid HTTP field name',
        'folded-header': b'Malformed HTTP field', 'bad-status': b'Malformed HTTP status line',
        'big-header': b'HTTP line too long', 'many-headers': b'HTTP headers too large',
        '101': b'protocol switching', '206': b'HTTP status 206', '204-length': b'Forbidden framing',
        'missing-location': b'redirect without Location', 'too-many-interim': b'Too many interim',
        'redirect-limit': b'redirect limit exceeded',
    }
    def test(self):
        result = self.run_download(target)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertEqual(self.saved_files(), [], (target, self.saved_files()))
        self.assertIn(b'Error:', result.stderr)
        self.assertIn(reasons[target.lstrip('/')], result.stderr)
    return test


for target in ['cycle', 'external', 'https', '404', '500', 'truncated', 'short-header', 'short-chunk',
               'missing-zero', 'bad-chunk', 'bad-chunk-end', 'bad-trailer', 'ambiguous', 'duplicate-length',
               'negative-length', 'overflow-length', 'bad-transfer', 'gzip', 'bad-header', 'folded-header',
               'bad-status', 'big-header', 'many-headers', '101', '206', '204-length', 'missing-location',
               'too-many-interim', 'redirect-limit']:
    setattr(Phase1, 'test_reject_' + target.replace('-', '_'), rejection_test('/' + target))


if __name__ == '__main__':
    unittest.main(verbosity=2)
