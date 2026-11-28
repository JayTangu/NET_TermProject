"""Static-resource discovery and offline-link integration tests (test tools only)."""
from collections import Counter
from html.parser import HTMLParser
from pathlib import Path
import re
import socketserver
import subprocess
import tempfile
import threading
import unittest
from urllib.parse import urlsplit, unquote, quote

from test_phase1 import EXE, PNG, ROOT, Server, response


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
            target = packet.split(b' ', 2)[1].decode('ascii')
            with self.server.lock:
                self.server.requests.append(target)
                data = self.server.responses.get(target, b'HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n')
            self.request.sendall(data)
        except OSError:
            pass


class Elements(HTMLParser):
    def __init__(self, source):
        super().__init__()
        self.elements = []
        self.feed(source)

    def handle_starttag(self, tag, attrs):
        self.elements.append((tag, dict(attrs)))

    def values(self, tag, attribute):
        return [attrs[attribute] for name, attrs in self.elements if name == tag and attribute in attrs]


def product_files(output):
    return [p for p in output.rglob('*') if p.is_file() and p.name != '.download_state.txt' and '.download_sources' not in p.relative_to(output).parts]


class Phase2(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = Server(('127.0.0.1', 0), Fixture)
        cls.server.lock = threading.Lock()
        cls.server.responses = {}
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
        self.temp = tempfile.TemporaryDirectory(prefix='wd2-')
        self.addCleanup(self.temp.cleanup)
        self.base_output = Path(self.temp.name) / '中文 space'
        self.output = self.base_output
        with self.server.lock:
            self.server.responses.clear()
            self.server.requests.clear()

    def route(self, target, body, mime='application/octet-stream'):
        self.server.responses[target] = response(body.encode() if isinstance(body, str) else body, mime.encode())

    def html(self, body, target='/'):
        self.route(target, body, 'text/html; charset=UTF-8')

    def css(self, body, target='/main.css'):
        self.route(target, body, 'text/css')

    def png(self, target='/icon.png'):
        self.route(target, PNG, 'image/png')

    def run_site(self, target='/', expected=0):
        process = subprocess.run([str(EXE), self.base + target, str(self.base_output)], capture_output=True, timeout=12)
        self.assertEqual(process.returncode, expected, (process.stdout, process.stderr))
        self.assertFalse(list(self.output.rglob('*.part')))
        match = re.search(r'^Saved: (.+)$', process.stdout.decode('utf-8'), re.M)
        self.assertIsNotNone(match, process.stdout)
        self.root = Path(match[1].strip())
        self.process = process
        return self.root.read_text(encoding='utf-8')

    def local(self, source, reference):
        parts = urlsplit(reference)
        self.assertEqual(parts.scheme, '', reference)
        self.assertFalse(parts.netloc, reference)
        self.assertNotIn('\\', reference)
        path = (source.parent / unquote(parts.path)).resolve()
        self.assertTrue(path.is_relative_to(self.output.resolve()), path)
        self.assertTrue(path.is_file(), path)
        return path

    def assert_requested(self, expected):
        with self.server.lock:
            actual = Counter(self.server.requests)
        self.assertEqual(actual, Counter(expected))

    def test_teacher_like_icons_and_depth_zero(self):
        original = '<a href="images.htm"><IMG SRC="/images/image_icon.png"></a><a href="docs.htm"><img src="/images/doc_icon.png"></a>'
        self.html(original)
        self.png('/images/image_icon.png')
        self.png('/images/doc_icon.png')
        document = Elements(self.run_site())
        for value in document.values('img', 'src'):
            self.assertEqual(self.local(self.root, value).read_bytes(), PNG)
        self.assertEqual(document.values('a', 'href'), [self.base + '/images.htm', self.base + '/docs.htm'])
        self.assert_requested(['/', '/images/image_icon.png', '/images/doc_icon.png'])
        self.assertIn(b'Completed files: 3', self.process.stdout)
        originals = list((self.output / '.download_sources').rglob('*.original'))
        self.assertEqual([p.read_text() for p in originals], [original])

    def test_html_quotes_case_relative_and_duplicates(self):
        self.html('<IMG SRC = ../icon.png><img SrC=\'/icon.png\'><img src="./../icon.png">', '/dir/page.htm')
        self.png()
        document = Elements(self.run_site('/dir/page.htm'))
        values = document.values('img', 'src')
        self.assertEqual(len(set(values)), 1)
        self.local(self.root, values[0])
        self.assert_requested(['/dir/page.htm', '/icon.png'])

    def test_base_entities_and_missing_links(self):
        self.html('<img src="../icon.png?a=1&amp;b=&#50;#sprite"><a href="next.htm#s">next</a>'
                  '<a href="#local">anchor</a><base href="/assets/sub/"><base href="/wrong/"><base target="_blank">')
        self.png('/assets/icon.png?a=1&b=2')
        source = self.run_site()
        document = Elements(source)
        value = document.values('img', 'src')[0]
        self.assertTrue(value.endswith('#sprite'))
        self.local(self.root, value)
        self.assertEqual(document.values('base', 'href'), [])
        self.assertEqual(document.values('base', 'target'), ['_blank'])
        self.assertEqual(document.values('a', 'href'), [self.base + '/assets/sub/next.htm#s', self.base + '/assets/sub/#local'])
        self.assert_requested(['/', '/assets/icon.png?a=1&b=2'])

    def test_inline_style_and_style_block(self):
        self.html('<div style="background: URL(&quot;/icon.png?x=1&amp;y=2#item&quot;)"></div>'
                  '<style>/* url(/fake.png) */ .x {background:url( /icon.png?x=1&y=2 )}</style>')
        self.png('/icon.png?x=1&y=2')
        source = self.run_site()
        style = Elements(source).values('div', 'style')[0]
        value = re.search(r'URL\("([^"]+)"\)', style)[1]
        self.local(self.root, value)
        self.assertIn('url(/fake.png)', source)
        self.assert_requested(['/', '/icon.png?x=1&y=2'])

    def test_stylesheet_import_cycle_and_font(self):
        self.html('<link rel="alternate stylesheet" href="/css/main.css"><script src="/app.js"></script>')
        self.css('@import "nested.css"; .x{background:url(../icon.png)} @font-face{src:url(../font.woff)}', '/css/main.css')
        self.css('@import url("main.css"); .y{background:url(../icon.png#x)}', '/css/nested.css')
        self.route('/app.js', 'window.fixtureLoaded=true;', 'text/javascript')
        self.route('/font.woff', b'font-binary')
        self.png()
        document = Elements(self.run_site())
        stylesheet = self.local(self.root, document.values('link', 'href')[0])
        nested = self.local(stylesheet, re.search(r'@import "([^"]+)"', stylesheet.read_text())[1])
        self.local(nested, re.search(r'url\("([^"]+)"\)', nested.read_text())[1])
        self.assert_requested(['/', '/css/main.css', '/app.js', '/css/nested.css', '/icon.png', '/font.woff'])
        self.assertIn(b'Completed files: 6', self.process.stdout)

    def test_css_escape_and_quoted_parenthesis(self):
        self.css(r'.x{background:url(\69 con.png)}.y{background:url("image(1).png")}.z{background:url(space\ image.png)}')
        for target in ['/icon.png', '/image(1).png', '/space%20image.png']:
            self.png(target)
        source = self.run_site('/main.css')
        for value in re.findall(r'url\("([^"]+)"\)', source):
            self.local(self.root, value)
        self.assert_requested(['/main.css', '/icon.png', '/image(1).png', '/space%20image.png'])

    def test_srcset(self):
        self.html('<img srcset="/a.png 1x, /b.png?x=1&amp;y=2 2x"><picture>'
                  '<source srcset="data:image/png;base64,AAA 1x, /a.png 2x"></picture>')
        self.png('/a.png')
        self.png('/b.png?x=1&y=2')
        document = Elements(self.run_site())
        for item in document.values('img', 'srcset')[0].split(','):
            self.local(self.root, item.strip().split()[0])
        self.assertIn('data:image/png;base64,AAA', document.values('source', 'srcset')[0])
        self.assert_requested(['/', '/a.png', '/b.png?x=1&y=2'])

    def test_srcset_data_without_descriptor(self):
        self.html('<img srcset="data:image/png;base64,AAA, /icon.png 2x">')
        self.png()
        document = Elements(self.run_site())
        self.assertIn('data:image/png;base64,AAA, ', document.values('img', 'srcset')[0])
        self.assert_requested(['/', '/icon.png'])

    def test_ignore_comments_script_and_raw_text(self):
        self.html('<!-- <img src="/fake1"> --><script>const x=\'<img src="/fake2">\';</script>'
                  '<title><img src="/fake3"></title><textarea><img src="/fake4"></textarea>'
                  '<style>.x{content:"url(/fake5)"}/* @import "/fake6" */</style><img src="/icon.png">')
        self.png()
        self.run_site()
        self.assert_requested(['/', '/icon.png'])

    def test_non_network_schemes_preserved(self):
        original = '<a href="mailto:test@example.com">mail</a><img src="data:image/png;base64,AAA">' \
                   '<a href="javascript:void(0)">JS</a><style>.x{background:url(data:image/png;base64,AAA)}</style>'
        self.html(original)
        source = self.run_site()
        self.assertEqual(source, original)
        self.assert_requested(['/'])
        self.assertFalse((self.output / '.download_sources').exists())

    def test_https_references_and_base(self):
        self.html('<base href="https://example.com:80/dir/"><img src="icon.png"><a href="../next">next</a>')
        document = Elements(self.run_site())
        self.assertEqual(document.values('img', 'src'), ['https://example.com:80/dir/icon.png'])
        self.assertEqual(document.values('a', 'href'), ['https://example.com:80/next'])
        self.assertIn(b'HTTPS/TLS is not implemented', self.process.stdout)
        self.assert_requested(['/'])

    def test_external_resources_not_fetched(self):
        self.html('<img src="//localhost:' + str(self.server.server_address[1]) + '/external.png">')
        document = Elements(self.run_site())
        self.assertTrue(document.values('img', 'src')[0].startswith('http://localhost:'))
        self.assertIn(b'external host disabled', self.process.stdout)
        self.assert_requested(['/'])

    def test_external_resource_redirect_blocked(self):
        self.html('<img src="/redirect"><img src="/icon.png">')
        self.server.responses['/redirect'] = b'HTTP/1.1 302 Found\r\nLocation: http://localhost/blocked\r\n\r\n'
        self.png()
        document = Elements(self.run_site(expected=1))
        self.assertEqual(document.values('img', 'src')[0], self.base + '/redirect')
        self.local(self.root, document.values('img', 'src')[1])
        self.assertIn(b'External-host redirect blocked', self.process.stderr)
        self.assert_requested(['/', '/redirect', '/icon.png'])

    def test_failed_resources_keep_online_reference(self):
        self.html('<img src="/missing.png#f"><img src="/short.png"><img src="/icon.png">')
        self.server.responses['/short.png'] = b'HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nx'
        self.png()
        document = Elements(self.run_site(expected=1))
        values = document.values('img', 'src')
        self.assertEqual(values[:2], [self.base + '/missing.png#f', self.base + '/short.png'])
        self.local(self.root, values[2])
        self.assertIn(b'Completed files: 2', self.process.stdout)
        self.assertIn(b'Failed objects/rewrites: 2', self.process.stdout)
        self.assert_requested(['/', '/missing.png', '/short.png', '/icon.png'])

    def test_redirect_alias_does_not_fetch_completed_object(self):
        self.html('<img src="/alias1"><img src="/alias2"><img src="/icon.png">')
        for alias in ['/alias1', '/alias2']:
            self.server.responses[alias] = b'HTTP/1.1 302 Found\r\nLocation: /icon.png\r\n\r\n'
        self.png()
        document = Elements(self.run_site())
        self.assertEqual(len(set(document.values('img', 'src'))), 1)
        self.local(self.root, document.values('img', 'src')[0])
        self.assert_requested(['/', '/alias1', '/alias2', '/icon.png'])
        self.assertIn(b'Completed files: 2', self.process.stdout)

    def test_intermediate_redirect_alias_mapping(self):
        self.html('<img src="/first"><img src="/middle"><a href="/middle#x">alias</a>')
        self.server.responses['/first'] = b'HTTP/1.1 302 Found\r\nLocation: /middle\r\n\r\n'
        self.server.responses['/middle'] = b'HTTP/1.1 302 Found\r\nLocation: /icon.png\r\n\r\n'
        self.png()
        document = Elements(self.run_site())
        self.assertEqual(len(set(document.values('img', 'src'))), 1)
        self.local(self.root, document.values('a', 'href')[0])
        self.assert_requested(['/', '/first', '/middle', '/icon.png'])

    def test_relative_css_urls_use_redirect_destination(self):
        self.html('<link rel="stylesheet" href="/style">')
        self.server.responses['/style'] = b'HTTP/1.1 302 Found\r\nLocation: /css/final.css\r\n\r\n'
        self.css('.x{background:url(../icon.png)}', '/css/final.css')
        self.png()
        document = Elements(self.run_site())
        stylesheet = self.local(self.root, document.values('link', 'href')[0])
        self.local(stylesheet, re.search(r'url\("([^"]+)"\)', stylesheet.read_text())[1])
        self.assert_requested(['/', '/style', '/css/final.css', '/icon.png'])

    def test_frame_resources_and_cycles(self):
        self.html('<iframe src="/frame.htm"></iframe>')
        self.html('<img src="/icon.png"><iframe src="/"></iframe><a href="/not-followed">next</a>', '/frame.htm')
        self.png()
        document = Elements(self.run_site())
        frame = self.local(self.root, document.values('iframe', 'src')[0])
        nested = Elements(frame.read_text())
        self.local(frame, nested.values('img', 'src')[0])
        self.assertEqual(self.local(frame, nested.values('iframe', 'src')[0]), self.root)
        self.assert_requested(['/', '/frame.htm', '/icon.png'])

    def test_extensionless_html_and_css(self):
        self.html('<link rel="stylesheet" href="/style">', '/page?q=1')
        self.css('.x{background:url(/icon.png)}', '/style')
        self.png()
        document = Elements(self.run_site('/page?q=1'))
        self.assertEqual(self.root.suffix, '.html')
        stylesheet = self.local(self.root, document.values('link', 'href')[0])
        self.assertEqual(stylesheet.suffix, '.css')
        self.assert_requested(['/page?q=1', '/style', '/icon.png'])

    def test_generic_mime_extension_fallback(self):
        self.route('/page.htm', '<img src="/icon.png">')
        self.png()
        document = Elements(self.run_site('/page.htm'))
        self.local(self.root, document.values('img', 'src')[0])
        self.assert_requested(['/page.htm', '/icon.png'])

    def test_explicit_text_plain_not_html(self):
        original = '<img src="/never.png">'
        self.route('/page.html', original, 'text/plain')
        self.assertEqual(self.run_site('/page.html'), original)
        self.assert_requested(['/page.html'])

    def test_fragment_and_query_identity(self):
        self.html('<img src="/icon.png?q=1#one"><img src="/icon.png?q=1#two">'
                  '<img src="/icon.png?q=2"><a href="#section">self</a>')
        self.png('/icon.png?q=1')
        self.png('/icon.png?q=2')
        document = Elements(self.run_site())
        values = document.values('img', 'src')
        self.assertEqual(self.local(self.root, values[0]), self.local(self.root, values[1]))
        self.assertNotEqual(self.local(self.root, values[0]), self.local(self.root, values[2]))
        self.assertTrue(values[0].endswith('#one'))
        self.assertTrue(values[1].endswith('#two'))
        self.assertEqual(self.local(self.root, document.values('a', 'href')[0]), self.root)
        self.assert_requested(['/', '/icon.png?q=1', '/icon.png?q=2'])

    def test_literal_spaces_and_unicode_resource(self):
        self.html('<img src="/中文 icon.png">')
        target = quote('/中文 icon.png')
        self.png(target)
        document = Elements(self.run_site())
        self.local(self.root, document.values('img', 'src')[0])
        self.assert_requested(['/', target])

    def test_inline_unquoted_style_attribute(self):
        self.html('<div style=background:url(/icon.png)></div>')
        self.png()
        document = Elements(self.run_site())
        style = document.values('div', 'style')[0]
        self.local(self.root, re.search(r'url\("([^"]+)"\)', style)[1])
        self.assert_requested(['/', '/icon.png'])

    def test_css_root_and_original_preserved(self):
        original = '@import url(/second.css); .x{background:url(/icon.png)}'
        self.css(original)
        self.css('body{color:#123456}', '/second.css')
        self.png()
        source = self.run_site('/main.css')
        for value in re.findall(r'url\("([^"]+)"\)', source):
            self.local(self.root, value)
        originals = list((self.output / '.download_sources').rglob('*.original'))
        self.assertEqual([p.read_text() for p in originals], [original])
        self.assert_requested(['/main.css', '/second.css', '/icon.png'])

    def test_statistics_exclude_original_copies(self):
        original = '<img src="/icon.png">'
        self.html(original)
        self.png()
        self.run_site()
        files = product_files(self.output)
        self.assertEqual(len(files), 2)
        saved = sum(p.stat().st_size for p in files)
        received = len(original.encode()) + len(PNG)
        self.assertIn(f'Saved bytes: {saved}'.encode(), self.process.stdout)
        self.assertIn(f'Received bytes: {received}'.encode(), self.process.stdout)

    def test_no_files_escape_output(self):
        self.html('<img src="/%2e%2e/CON.png"><img src="/a%3Ab.png">')
        self.png('/%2e%2e/CON.png')
        self.png('/a%3Ab.png')
        document = Elements(self.run_site())
        for value in document.values('img', 'src'):
            self.local(self.root, value)
        self.assert_requested(['/', '/%2e%2e/CON.png', '/a%3Ab.png'])

    def test_same_host_other_port_allowed(self):
        second = Server(('127.0.0.1', 0), Fixture)
        second.lock = threading.Lock()
        second.responses = {'/icon.png': response(PNG, b'image/png')}
        second.requests = []
        thread = threading.Thread(target=second.serve_forever, daemon=True)
        thread.start()
        try:
            self.html('<img src="http://127.0.0.1:' + str(second.server_address[1]) + '/icon.png">')
            document = Elements(self.run_site())
            self.local(self.root, document.values('img', 'src')[0])
            self.assertEqual(second.requests, ['/icon.png'])
            self.assert_requested(['/'])
        finally:
            second.shutdown()
            second.server_close()
            thread.join()

    def test_style_entity_hex_url(self):
        self.html('<img src="&#x2f;icon.png"><style>.x{background:url(\'/icon.png\')}</style>')
        self.png()
        document = Elements(self.run_site())
        self.local(self.root, document.values('img', 'src')[0])
        self.assert_requested(['/', '/icon.png'])

    def test_bare_href_preserved(self):
        self.html('<a href>self</a><img src>')
        source = self.run_site()
        self.assertEqual(source, '<a href>self</a><img src>')
        self.assert_requested(['/'])

    def test_external_css_resource_policy(self):
        self.html('<link rel="stylesheet" href="/main.css">')
        self.css('.x{background:url(//localhost/never.png)}')
        document = Elements(self.run_site())
        stylesheet = self.local(self.root, document.values('link', 'href')[0])
        self.assertIn('url("http://localhost/never.png")', stylesheet.read_text())
        self.assert_requested(['/', '/main.css'])

    def test_resource_directory_junction_rejected(self):
        self.html('<img src="/assets/icon.png">')
        self.png('/assets/icon.png')
        outside = Path(self.temp.name) / 'outside'
        outside.mkdir()
        host = self.output / ('h_127.0.0.1~p' + str(self.server.server_address[1]))
        host.mkdir(parents=True)
        junction = host / 'd_assets'
        process = subprocess.run(['cmd', '/c', 'mklink', '/J', str(junction), str(outside)], capture_output=True)
        if process.returncode:
            self.skipTest('Cannot create test junction.')
        try:
            document = Elements(self.run_site(expected=1))
            self.assertEqual(document.values('img', 'src'), [self.base + '/assets/icon.png'])
            self.assertEqual(list(outside.iterdir()), [])
            self.assertIn(b'reparse point', self.process.stderr)
        finally:
            junction.rmdir()

    def test_storage_identity_unit(self):
        exe = Path(self.temp.name) / 'test_storage.exe'
        process = subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Wpedantic',
                                  '-I' + str(ROOT / 'include'), str(ROOT / 'tests/test_storage.cpp'),
                                  str(ROOT / 'src/parser.cpp'), str(ROOT / 'src/storage.cpp'), '-o', str(exe),
                                  '-municode', '-static', '-lws2_32'], capture_output=True, timeout=40)
        self.assertEqual(process.returncode, 0, process.stderr)
        process = subprocess.run([str(exe), str(self.output)], capture_output=True, timeout=5)
        self.assertEqual(process.returncode, 0, process.stderr)


if __name__ == '__main__':
    unittest.main(verbosity=2)
