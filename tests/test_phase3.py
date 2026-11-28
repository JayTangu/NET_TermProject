"""Depth/BFS, external-site policy and corresponding CLI acceptance tests."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import tempfile
import threading
import unittest
from urllib.parse import urlsplit, unquote

from test_phase1 import EXE, PNG, Server, response
from test_phase2 import Fixture, Elements, product_files


class Phase3(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = Server(('127.0.0.1', 0), Fixture)
        cls.server.lock = threading.Lock()
        cls.server.responses = {}
        cls.server.requests = []
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = 'http://127.0.0.1:' + str(cls.server.server_address[1])
        cls.external = 'http://localhost:' + str(cls.server.server_address[1])

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='wd3-')
        self.addCleanup(self.temp.cleanup)
        self.base_output = Path(self.temp.name) / '中文 output'
        self.output = self.base_output
        with self.server.lock:
            self.server.responses.clear()
            self.server.requests.clear()

    def route(self, target, body, mime='text/html'):
        self.server.responses[target] = response(body.encode() if isinstance(body, str) else body, mime.encode())

    def redirect(self, source, target):
        self.server.responses[source] = b'HTTP/1.1 302 Found\r\nLocation: ' + target.encode() + b'\r\n\r\n'

    def run_site(self, depth=None, external=None, target='/', expected=0, interactive=False):
        self.output = self.base_output
        args = [str(EXE), self.base + target, str(self.base_output)]
        data = None
        if interactive:
            args = [str(EXE)]
            data = (self.base + target + '\n' + str(self.base_output) + '\n' + str(depth or 0) + '\n' + (external or 'no') + '\n\n\n\n\n').encode()
        else:
            if depth is not None:
                args += ['--depth', str(depth)]
            if external is not None:
                args += ['--external', external]
        self.process = subprocess.run(args, input=data, capture_output=True, timeout=15)
        self.assertEqual(self.process.returncode, expected, (self.process.stdout, self.process.stderr))
        self.assertFalse(list(self.output.rglob('*.part')))
        saved = re.search(r'Saved: (.+)$', self.process.stdout.decode('utf-8'), re.M)
        self.assertIsNotNone(saved, self.process.stdout)
        self.root = Path(saved[1].strip())
        return Elements(self.root.read_text(encoding='utf-8'))

    def assert_requested(self, expected):
        with self.server.lock:
            actual = list(self.server.requests)
        self.assertEqual(Counter(actual), Counter(expected), actual)

    def local(self, parent, reference):
        parts = urlsplit(reference)
        self.assertFalse(parts.scheme, reference)
        self.assertFalse(parts.netloc, reference)
        path = (parent.parent / unquote(parts.path)).resolve()
        self.assertTrue(path.is_relative_to(self.output.resolve()), path)
        self.assertTrue(path.is_file(), path)
        return path

    def graph(self):
        self.route('/', '<a href="/a">a</a><a href="/b">b</a><img src="/root.png">')
        self.route('/a', '<a href="/two">two</a><a href="/">root</a><img src="/a.png">')
        self.route('/b', '<a href="/two#part">two</a><link rel="stylesheet" href="/b.css">')
        self.route('/two', '<img src="/two.png"><a href="/three">three</a><a href="/a">a</a>')
        self.route('/three', 'depth three')
        self.route('/b.css', 'body{background:url(/b.png)}', 'text/css')
        for path in ['/root.png', '/a.png', '/b.png', '/two.png']:
            self.route(path, PNG, 'image/png')

    def test_default_depth_zero(self):
        self.graph()
        document = self.run_site()
        self.assert_requested(['/', '/root.png'])
        self.assertEqual(document.values('a', 'href'), [self.base + '/a', self.base + '/b'])

    def test_explicit_depth_zero(self):
        self.graph()
        self.run_site(0)
        self.assert_requested(['/', '/root.png'])

    def test_depth_one(self):
        self.graph()
        document = self.run_site(1)
        self.assert_requested(['/', '/root.png', '/a', '/b', '/a.png', '/b.css', '/b.png'])
        for value in document.values('a', 'href'):
            self.local(self.root, value)
        self.assertIn(b'Completed files: 7', self.process.stdout)

    def test_depth_two_and_bfs(self):
        self.graph()
        document = self.run_site(2)
        self.assert_requested(['/', '/root.png', '/a', '/b', '/a.png', '/b.css', '/b.png', '/two', '/two.png'])
        requests = self.server.requests
        self.assertLess(requests.index('/root.png'), requests.index('/a'))
        self.assertLess(requests.index('/b'), requests.index('/two'))
        self.assertLess(requests.index('/b.png'), requests.index('/two'))
        a = self.local(self.root, document.values('a', 'href')[0])
        two = self.local(a, Elements(a.read_text()).values('a', 'href')[0])
        self.assertEqual(Elements(two.read_text()).values('a', 'href')[0], self.base + '/three')
        self.assertIn(b'Completed files: 9', self.process.stdout)

    def test_resources_at_max_depth_keep_the_same_depth(self):
        self.route('/', '<a href="/a">a</a>')
        self.route('/a', '<link rel="stylesheet" href="/one.css"><iframe src="/frame"></iframe><a href="/not">next</a>')
        self.route('/one.css', '@import "/two.css";', 'text/css')
        self.route('/two.css', 'body{background:url(/icon.png)}', 'text/css')
        self.route('/frame', '<img src="/icon.png"><a href="/not">next</a>')
        self.route('/icon.png', PNG, 'image/png')
        self.run_site(1)
        self.assert_requested(['/', '/a', '/one.css', '/frame', '/two.css', '/icon.png'])

    def test_shallower_resource_path_replaces_pending_deeper_page(self):
        self.route('/', '<a href="/early">early</a><a href="/late">late</a>')
        self.route('/early', '<a href="/shared">shared</a>')
        self.route('/late', '<iframe src="/shared"></iframe>')
        self.route('/shared', '<a href="/child">child</a>')
        self.route('/child', '<img src="/child.png">')
        self.route('/child.png', PNG, 'image/png')
        self.run_site(2)
        self.assert_requested(['/', '/early', '/late', '/shared', '/child', '/child.png'])
        self.assertLess(self.server.requests.index('/shared'), self.server.requests.index('/child'))
        self.assertEqual(len(list((self.output / 'depth_1').rglob('f_shared~*.html'))), 1)
        self.assertEqual(len(list((self.output / 'depth_2').rglob('f_child~*.html'))), 1)
        self.assertFalse(list((self.output / 'depth_2').rglob('f_shared~*.html')))

    def test_root_level_resources_drain_before_next_page_level(self):
        self.route('/', '<a href="/page">page</a><iframe src="/frame0"></iframe>')
        self.route('/frame0', '<iframe src="/frame1"></iframe>')
        self.route('/frame1', '<iframe src="/shared"></iframe>')
        self.route('/shared', '<a href="/child">child</a>')
        self.route('/page', '<a href="/shared">shared</a>')
        self.route('/child', 'child')
        self.run_site(1)
        self.assert_requested(['/', '/frame0', '/frame1', '/shared', '/page', '/child'])
        self.assertLess(self.server.requests.index('/shared'), self.server.requests.index('/page'))

    def test_cycles_fragments_and_duplicate_pages(self):
        self.route('/', '<a href="/a#one">a</a><a href="/a#two">a</a><a href="#self">self</a>')
        self.route('/a', '<a href="/">root</a><a href="/a">self</a>')
        document = self.run_site(9)
        self.assert_requested(['/', '/a'])
        links = document.values('a', 'href')
        self.assertTrue(links[0].endswith('#one'))
        self.assertTrue(links[1].endswith('#two'))
        self.assertEqual(self.local(self.root, links[0]), self.local(self.root, links[1]))

    def test_query_pages_are_distinct(self):
        self.route('/', '<a href="/p?q=1">1</a><a href="/p?q=2">2</a>')
        self.route('/p?q=1', '<a href="/p?q=2">2</a>')
        self.route('/p?q=2', '<a href="/p?q=1">1</a>')
        document = self.run_site(2)
        self.assert_requested(['/', '/p?q=1', '/p?q=2'])
        values = document.values('a', 'href')
        self.assertNotEqual(self.local(self.root, values[0]), self.local(self.root, values[1]))

    def test_depth_boundary_does_not_request_redirect_or_failures(self):
        self.route('/', '<a href="/alias">alias</a><a href="/missing">missing</a>')
        self.redirect('/alias', '/target')
        self.run_site(0)
        self.assert_requested(['/'])

    def test_page_redirect_keeps_depth_and_final_base(self):
        self.route('/', '<a href="/alias">alias</a>')
        self.redirect('/alias', '/dir/page.htm')
        self.route('/dir/page.htm', '<img src="icon.png"><a href="child.htm">child</a>')
        self.route('/dir/icon.png', PNG, 'image/png')
        self.route('/dir/child.htm', 'child')
        document = self.run_site(2)
        self.assert_requested(['/', '/alias', '/dir/page.htm', '/dir/icon.png', '/dir/child.htm'])
        self.local(self.root, document.values('a', 'href')[0])

    def test_completed_resource_can_also_be_a_navigation_page(self):
        self.route('/', '<iframe src="/shared"></iframe><a href="/alias">alias</a>')
        self.route('/shared', '<a href="/child">child</a>')
        self.redirect('/alias', '/shared')
        self.route('/child', 'child')
        document = self.run_site(1)
        self.assert_requested(['/', '/shared', '/alias', '/child'])
        self.assertEqual(self.local(self.root, document.values('iframe', 'src')[0]), self.local(self.root, document.values('a', 'href')[0]))

    def test_external_no_blocks_pages_and_resources(self):
        self.route('/', '<a href="' + self.external + '/outside">outside</a><img src="' + self.external + '/icon.png">')
        document = self.run_site(1, 'no')
        self.assert_requested(['/'])
        self.assertEqual(document.values('a', 'href'), [self.external + '/outside'])
        self.assertIn(b'Skipped objects: 2', self.process.stdout)

    def test_external_yes_downloads_pages_and_resources(self):
        self.route('/', '<a href="' + self.external + '/outside">outside</a><img src="' + self.external + '/icon.png">')
        self.route('/outside', '<img src="/icon.png"><a href="' + self.base + '/">root</a>')
        self.route('/icon.png', PNG, 'image/png')
        document = self.run_site(1, 'yes')
        self.assert_requested(['/', '/outside', '/icon.png'])
        self.local(self.root, document.values('a', 'href')[0])
        self.local(self.root, document.values('img', 'src')[0])
        hosts = {p.parts[0] for p in (f.relative_to(self.output) for f in product_files(self.output))}
        self.assertTrue(any(h.startswith('h_localhost') for h in hosts))
        self.assertTrue(any(h.startswith('h_127.0.0.1') for h in hosts))

    def test_external_yes_still_respects_depth(self):
        self.route('/', '<a href="' + self.external + '/outside">outside</a><img src="' + self.external + '/icon.png">')
        self.route('/icon.png', PNG, 'image/png')
        self.run_site(0, 'yes')
        self.assert_requested(['/', '/icon.png'])

    def test_external_css_import_and_resources_yes(self):
        self.route('/', '<link rel="stylesheet" href="/main.css">')
        self.route('/main.css', '@import "' + self.external + '/external.css";', 'text/css')
        self.route('/external.css', 'body{background:url(/icon.png)}', 'text/css')
        self.route('/icon.png', PNG, 'image/png')
        self.run_site(0, 'yes')
        self.assert_requested(['/', '/main.css', '/external.css', '/icon.png'])

    def test_external_css_import_no(self):
        self.route('/', '<link rel="stylesheet" href="/main.css">')
        self.route('/main.css', '@import "' + self.external + '/external.css";', 'text/css')
        self.run_site(0, 'no')
        self.assert_requested(['/', '/main.css'])

    def test_cross_depth_css_reuses_root_image(self):
        self.route('/', '<img src="/icon.png"><a href="/page">page</a>')
        self.route('/page', '<link rel="stylesheet" href="/main.css">')
        self.route('/main.css', 'body{background:url(/icon.png)}', 'text/css')
        self.route('/icon.png', PNG, 'image/png')
        document = self.run_site(1)
        page = self.local(self.root, document.values('a', 'href')[0])
        stylesheet = self.local(page, Elements(page.read_text()).values('link', 'href')[0])
        image = self.local(self.root, document.values('img', 'src')[0])
        value = re.search(r'url\("([^"]+)"\)', stylesheet.read_text())[1]
        self.assertEqual(self.local(stylesheet, value), image)
        self.assertTrue(stylesheet.is_relative_to(self.output / 'depth_1'))
        self.assertFalse(image.is_relative_to(self.output / 'depth_1'))
        originals = list((self.output / 'depth_1/.download_sources').rglob('*.original'))
        self.assertIn('body{background:url(/icon.png)}', [p.read_text() for p in originals])
        self.assert_requested(['/', '/page', '/main.css', '/icon.png'])

    def test_external_redirect_on_child_no(self):
        self.route('/', '<a href="/alias">outside</a>')
        self.redirect('/alias', self.external + '/outside')
        document = self.run_site(1, 'no', expected=1)
        self.assert_requested(['/', '/alias'])
        self.assertEqual(document.values('a', 'href'), [self.base + '/alias'])
        self.assertIn(b'External-host redirect blocked', self.process.stderr)

    def test_external_redirect_on_child_yes(self):
        self.route('/', '<a href="/alias">outside</a>')
        self.redirect('/alias', self.external + '/outside')
        self.route('/outside', '<img src="/icon.png">')
        self.route('/icon.png', PNG, 'image/png')
        document = self.run_site(1, 'yes')
        self.assert_requested(['/', '/alias', '/outside', '/icon.png'])
        self.local(self.root, document.values('a', 'href')[0])

    def test_external_redirect_on_root_yes(self):
        self.redirect('/', self.external + '/landing')
        self.route('/landing', '<a href="/child">child</a>')
        self.route('/child', 'external child')
        self.run_site(1, 'yes')
        self.assert_requested(['/', '/landing', '/child'])
        self.assertTrue(self.root.parent.name.startswith('h_localhost'))

    def test_external_redirect_on_root_no(self):
        self.redirect('/', self.external + '/landing')
        process = subprocess.run([str(EXE), self.base + '/', str(self.base_output), '--external', 'no'], capture_output=True, timeout=10)
        self.assertEqual(process.returncode, 1)
        self.assertIn(b'External-host redirect blocked', process.stderr)
        self.assert_requested(['/'])
        self.assertEqual(product_files(self.output), [])

    def test_every_redirect_hop_checks_external_policy(self):
        self.route('/', '<a href="/first">first</a>')
        self.redirect('/first', '/second')
        self.redirect('/second', self.external + '/outside')
        self.run_site(1, 'no', expected=1)
        self.assert_requested(['/', '/first', '/second'])

    def test_https_stays_unsupported_with_external_yes(self):
        self.route('/', '<a href="https://localhost/page">page</a><img src="https://localhost/icon.png">')
        self.run_site(1, 'yes')
        self.assert_requested(['/'])
        self.assertIn(b'HTTPS/TLS is not implemented', self.process.stdout)

    def test_area_links_followed_form_and_metadata_not_submitted(self):
        self.route('/', '<area href="/area"><form action="/submit"></form><link rel="canonical" href="/canonical">')
        self.route('/area', 'area')
        self.run_site(1)
        self.assert_requested(['/', '/area'])

    def test_href_binary_document_downloaded_once(self):
        self.route('/', '<a href="/file.pdf">doc</a><a href="/file.pdf#p1">same doc</a>')
        body = b'%PDF-fixture\x00\xff'
        self.route('/file.pdf', body, 'application/pdf')
        document = self.run_site(1)
        path = self.local(self.root, document.values('a', 'href')[0])
        self.assertEqual(path.read_bytes(), body)
        self.assert_requested(['/', '/file.pdf'])

    def test_failed_alias_target_not_requested_twice(self):
        self.route('/', '<img src="/first"><a href="/second">second</a>')
        self.redirect('/first', '/missing')
        self.redirect('/second', '/missing')
        self.run_site(1, expected=1)
        self.assert_requested(['/', '/first', '/missing', '/second'])
        self.assertIn(b'Previously failed URL', self.process.stderr)

    def test_interactive_matches_cli_options(self):
        self.route('/', '<a href="' + self.external + '/page">page</a>')
        self.route('/page', 'page')
        self.run_site(1, 'yes', interactive=True)
        self.assert_requested(['/', '/page'])
        self.assertIn(b'Recursion depth', self.process.stdout)
        self.assertIn(b'Download external hosts?', self.process.stdout)

    def test_option_order_and_case(self):
        self.route('/', '<a href="/page">page</a>')
        self.route('/page', 'page')
        process = subprocess.run([str(EXE), self.base + '/', str(self.base_output), '--external', 'NO', '--depth', '1'], capture_output=True, timeout=10)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assert_requested(['/', '/page'])

    def test_invalid_options_before_network(self):
        self.route('/', 'must not be requested')
        for options in [['--depth', '-1'], ['--depth', '1.5'], ['--depth', '2147483648'], ['--depth', ''],
                        ['--depth', '+1'], ['--depth'], ['--external'], ['--external', 'maybe'],
                        ['--external', ''], ['--depth', '1', '--depth', '2'],
                        ['--external', 'yes', '--external', 'no'], ['--threads', '0'], ['--unknown', '1']]:
            with self.subTest(options=options):
                process = subprocess.run([str(EXE), self.base + '/', str(self.base_output)] + options, capture_output=True, timeout=5)
                self.assertEqual(process.returncode, 1)
                self.assertIn(b'Error:', process.stderr)
        self.assert_requested([])
        self.assertFalse(self.output.exists())


if __name__ == '__main__':
    unittest.main(verbosity=2)
