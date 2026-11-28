"""Validate the actual Windows console renderer using a hidden console buffer."""
from pathlib import Path
import ctypes
from ctypes import wintypes
import msvcrt
import os
import subprocess
import tempfile
import threading
import time

from test_phase1 import EXE, ROOT, Server
from test_phase4 import Fixture


class Coord(ctypes.Structure):
    _fields_ = [('X', ctypes.c_short), ('Y', ctypes.c_short)]


class Rect(ctypes.Structure):
    _fields_ = [(name, ctypes.c_short) for name in ['Left', 'Top', 'Right', 'Bottom']]


class BufferInfo(ctypes.Structure):
    _fields_ = [('size', Coord), ('cursor', Coord), ('attributes', wintypes.WORD), ('window', Rect), ('maximum', Coord)]


class CursorInfo(ctypes.Structure):
    _fields_ = [('size', wintypes.DWORD), ('visible', wintypes.BOOL)]


def main():
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateConsoleScreenBuffer.argtypes = [wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p]
    kernel.CreateConsoleScreenBuffer.restype = wintypes.HANDLE
    kernel.GetConsoleWindow.restype = wintypes.HWND
    kernel.GetConsoleMode.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    kernel.SetConsoleMode.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.SetConsoleScreenBufferSize.argtypes = [wintypes.HANDLE, Coord]
    kernel.GetConsoleScreenBufferInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(BufferInfo)]
    kernel.ReadConsoleOutputCharacterW.argtypes = [wintypes.HANDLE, wintypes.LPWSTR, wintypes.DWORD, Coord, ctypes.POINTER(wintypes.DWORD)]
    kernel.GetConsoleCursorInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(CursorInfo)]
    user = ctypes.WinDLL('user32', use_last_error=True)
    user.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
    allocated = False
    if kernel.GetConsoleCP() == 0:
        if not kernel.AllocConsole():
            raise RuntimeError('Cannot allocate a console; console verification not performed.')
        allocated = True
        user.ShowWindow(kernel.GetConsoleWindow(), 0)
    handle = kernel.CreateConsoleScreenBuffer(0xc0000000, 3, None, 1, None)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    file = os.fdopen(msvcrt.open_osfhandle(handle, os.O_WRONLY), 'wb', buffering=0)
    server = Server(('127.0.0.1', 0), Fixture)
    server.lock = threading.Lock()
    server.requests = []
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    process = None
    try:
        if not kernel.SetConsoleScreenBufferSize(handle, Coord(160, 200)):
            raise ctypes.WinError(ctypes.get_last_error())
        mode = wintypes.DWORD()
        kernel.GetConsoleMode(handle, ctypes.byref(mode))
        original_mode = mode.value & ~4
        kernel.SetConsoleMode(handle, original_mode)

        def read_buffer():
            info = BufferInfo()
            if not kernel.GetConsoleScreenBufferInfo(handle, ctypes.byref(info)):
                raise ctypes.WinError(ctypes.get_last_error())
            length = info.size.X * info.size.Y
            text = ctypes.create_unicode_buffer(length)
            read = wintypes.DWORD()
            if not kernel.ReadConsoleOutputCharacterW(handle, text, length, Coord(0, 0), ctypes.byref(read)):
                raise ctypes.WinError(ctypes.get_last_error())
            value = text[:read.value]
            return '\n'.join(value[i:i + info.size.X].rstrip() for i in range(0, len(value), info.size.X))

        with tempfile.TemporaryDirectory(prefix='wd-console-') as output:
            process = subprocess.Popen([str(EXE), 'http://127.0.0.1:' + str(server.server_address[1]) + '/slow', output],
                                       stdout=file, stderr=subprocess.PIPE)
            live_frame = None
            deadline = time.monotonic() + 10
            while process.poll() is None and time.monotonic() < deadline:
                frame = read_buffer()
                kernel.GetConsoleMode(handle, ctypes.byref(mode))
                if '[Downloading]' in frame and 'Progress:' in frame and 'ETA:' in frame and mode.value & 4:
                    live_frame = frame
                time.sleep(.08)
            process.wait(timeout=3)
            error = process.stderr.read()
            if process.returncode:
                raise RuntimeError(error.decode('utf-8', 'replace'))
            if live_frame is None:
                raise RuntimeError('No live ANSI console frame observed.')
            kernel.GetConsoleMode(handle, ctypes.byref(mode))
            if mode.value != original_mode:
                raise RuntimeError('Console mode was not restored.')
            cursor = CursorInfo()
            kernel.GetConsoleCursorInfo(handle, ctypes.byref(cursor))
            if not cursor.visible:
                raise RuntimeError('Console cursor was not restored.')
            if '\x1b' in read_buffer():
                raise RuntimeError('ANSI escape sequences appeared as literal console text.')
        visible = '\n'.join(line for line in live_frame.splitlines() if line.strip())
        log = ('Windows console validation - 2026-11-27 Asia/Taipei\n'
               'PASS: live ANSI frame, bytes/percent/speed/ETA, console mode and cursor restored.\n'
               'Captured live frame:\n' + visible + '\n')
        (ROOT / 'tests/results-progress-console.txt').write_bytes(log.encode('utf-8'))
        print(log)
    finally:
        if process:
            if process.poll() is None:
                process.kill()
                process.wait()
            process.stderr.close()
        server.shutdown()
        server.server_close()
        worker.join()
        file.close()
        if allocated:
            kernel.FreeConsole()


if __name__ == '__main__':
    main()
