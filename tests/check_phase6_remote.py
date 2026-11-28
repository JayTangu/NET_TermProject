"""Manual acceptance against the teacher's HTTP site; creates only stage 6 demo outputs."""
from pathlib import Path
import hashlib
import subprocess
import sys

from test_phase1 import EXE, ROOT
from test_phase2 import product_files

URL = 'http://hsccl.mooo.com/index.htm'
full = ROOT / 'phase6_demo'
filtered = ROOT / 'phase6_jpg_demo'


def run(directory, options, mode=None):
    args = [str(EXE), URL, str(directory)] + options
    if mode: args += [mode]
    elif (directory / '.download_state.txt').exists(): args += ['--restart']
    result = subprocess.run(args, capture_output=True, timeout=180)
    sys.stdout.buffer.write(result.stdout)
    sys.stdout.buffer.write(result.stderr)
    sys.stdout.flush()
    if result.returncode: raise RuntimeError('Downloader failed: '+str(result.returncode))
    if list(directory.rglob('*.part')): raise AssertionError('Temporary file left behind')
    return result.stdout.decode('utf-8')


if __name__ == '__main__':
    args = ['--depth', '3', '--external', 'no', '--threads', '4']
    text = run(full, args)
    assert 'Completed files: 41' in text, text
    files = product_files(full)
    old = ROOT / 'depth3_demo'
    for file in files:
        reference = old / file.relative_to(full)
        assert reference.is_file(), reference
        assert hashlib.sha256(file.read_bytes()).digest() == hashlib.sha256(reference.read_bytes()).digest(), file
    print('PASS: 41 objects; every file matches the previously verified single-worker depth-3 download.', flush=True)
    text = run(filtered, args+['--type', 'jpg', '--min-size', '100KB'])
    expected = sorted(p.relative_to(full) for p in files if p.suffix.lower() in ('.jpg', '.jpeg') and p.stat().st_size > 102400)
    actual = sorted(p.relative_to(filtered) for p in product_files(filtered))
    assert actual == expected, (actual, expected)
    for path in actual:
        body = (filtered/path).read_bytes()
        assert len(body) > 102400, path
        assert body == (full/path).read_bytes(), path
        if body[:8] == b'\x89PNG\r\n\x1a\n':
            print('NOTE: server labels '+str(path)+' as image/jpeg, but its bytes are PNG; filtering follows Content-Type.', flush=True)
    print('PASS: JPG AND >100KB selected exactly '+str(len(actual))+' matching images.', flush=True)
    for directory in [full, filtered]:
        text = run(directory, [], '--resume')
        assert 'Received bytes: 0' in text, text
    print('PASS: complete resume receives zero bytes for both tasks.', flush=True)
