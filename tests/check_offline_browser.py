"""Edge headless acceptance check. The fixture server is stopped before browsing.

This is a development test, not part of downloader.exe. Requires installed Edge.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import threading

from test_phase1 import EXE, PNG, ROOT, Server, response
from test_phase2 import Fixture


def browse(edge, page, profile, screenshot=None):
    args = [str(edge), '--headless', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
            '--disable-background-networking', '--host-resolver-rules=MAP * ~NOTFOUND',
            '--virtual-time-budget=3000', '--window-size=1000,760', '--dump-dom',
            '--user-data-dir=' + str(profile)]
    if screenshot:
        args.append('--screenshot=' + str(screenshot))
    args.append(page.as_uri())
    result = subprocess.run(args, capture_output=True, timeout=40, creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode:
        raise RuntimeError('Edge failed: ' + result.stderr.decode('utf-8', 'replace')[-2000:])
    return result.stdout.decode('utf-8', 'replace')


def main():
    paths = [Path(os.environ.get('PROGRAMFILES(X86)', 'C:/Program Files (x86)')) / 'Microsoft/Edge/Application/msedge.exe',
             Path(os.environ.get('PROGRAMFILES', 'C:/Program Files')) / 'Microsoft/Edge/Application/msedge.exe']
    edge = next((p for p in paths if p.is_file()), None)
    if not edge:
        raise RuntimeError('Edge is not installed; browser verification was not performed.')
    log = ['Offline browser validation - 2026-11-27 Asia/Taipei',
           'Browser: Microsoft Edge headless; DNS blocked using MAP * ~NOTFOUND.']
    with tempfile.TemporaryDirectory(prefix='wd-browser-') as folder:
        temporary = Path(folder)
        server = Server(('127.0.0.1', 0), Fixture)
        server.lock = threading.Lock()
        server.requests = []
        html = ('<!doctype html><html><head><title>Offline test</title>'
                '<link rel="stylesheet" href="/css/main.css"></head><body>'
                '<h1>Offline fixture</h1><img src="/icon.png"><script src="/app.js"></script></body></html>')
        script = ("window.addEventListener('load',()=>{document.body.dataset.offlineCheck="
                  "document.querySelector('img').naturalWidth===1 && "
                  "getComputedStyle(document.body).backgroundColor==='rgb(240, 248, 255)' && "
                  "getComputedStyle(document.body).color==='rgb(0, 128, 0)' ? 'PASS' : 'FAIL';});")
        server.responses = {
            '/': response(html.encode(), b'text/html'),
            '/icon.png': response(PNG, b'image/png'),
            '/app.js': response(script.encode(), b'text/javascript'),
            '/css/main.css': response(b'@import "nested.css";body{background-color:#f0f8ff;background-image:url(../icon.png)}', b'text/css'),
            '/css/nested.css': response(b'body{color:green}', b'text/css'),
        }
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            result = subprocess.run([str(EXE), 'http://127.0.0.1:' + str(server.server_address[1]) + '/',
                                     str(temporary / 'downloads')], capture_output=True, timeout=12)
            if result.returncode:
                raise RuntimeError(result.stderr.decode('utf-8', 'replace'))
        finally:
            server.shutdown()
            server.server_close()
            thread.join()
        page = next((temporary / 'downloads').rglob('*.html'))
        dom = browse(edge, page, temporary / 'profile-fixture')
        if 'data-offline-check="PASS"' not in dom:
            raise RuntimeError('Offline image/CSS/imported CSS/script check failed: ' + dom)
        log.append('Fixture HTTP server stopped before browser launch.')
        log.append('PASS: local PNG naturalWidth=1; stylesheet background color; imported CSS color; external JS executed.')
        teacher = next((ROOT / 'output').glob('h_*/*.htm'), None)
        if teacher is None:
            raise RuntimeError('The depth-0 teacher page in output/h_* is missing; browser check was not performed.')
        screenshot = ROOT / 'tests/offline-teacher.png'
        dom = browse(edge, teacher, temporary / 'profile-teacher', screenshot)
        if not screenshot.is_file() or screenshot.stat().st_size == 0:
            raise RuntimeError('Teacher page screenshot missing.')
        log.append('Teacher file: ' + str(teacher.relative_to(ROOT)))
        log.append('Teacher screenshot: tests/offline-teacher.png (generated for visual review).')
    text = '\n'.join(log) + '\n'
    (ROOT / 'tests/results-offline-browser.txt').write_bytes(text.encode('utf-8'))
    print(text)


if __name__ == '__main__':
    main()
