"""capture_imgui_menu.py -- screenshot the in-game ImGui menu from the test host.

WHY
    The in-game menu (Insert key) is drawn by ImGui inside the D3D11 Present
    hook. It cannot be screenshotted from the real game without playing a match,
    but the D3D11 test host renders the exact same ImGui code path -- same style,
    same colours, same layout. So the host is a valid way to *see* the menu.

    What the host cannot show is game data (champion names, skins), because there
    is no game client. That is fine: colour, rounding, spacing and typography are
    all observable.

HOW
    Launch d3d11_host.exe with the proxy DLL, wait for FIRST DRAW, then capture
    the host window with PrintWindow. The host window is 900x700 and the menu is
    drawn at (20,20) inside it.

USAGE
    python tools/diagnostics/capture_imgui_menu.py [--out shot.png] [--wait 8]
"""

import ctypes
import ctypes.wintypes as wt
import os
import struct
import subprocess
import sys
import time
import zlib

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32

REPO = r"C:\Users\wang\Desktop\R3nzSkin"


def dpi_aware():
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(2)
    except Exception:
        try:
            user32.SetProcessDPIAware()
        except Exception:
            pass


def find_window(substr):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, lparam):
        if not user32.IsWindowVisible(hwnd):
            return True
        n = user32.GetWindowTextLengthW(hwnd)
        if n == 0:
            return True
        buf = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(hwnd, buf, n + 1)
        if substr.lower() in buf.value.lower():
            found.append((hwnd, buf.value))
        return True

    user32.EnumWindows(cb, 0)
    return found


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
        ("biPlanes", wt.WORD), ("biBitCount", wt.WORD),
        ("biCompression", wt.DWORD), ("biSizeImage", wt.DWORD),
        ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
        ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD),
    ]


def grab(hwnd, path):
    r = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    if w <= 0 or h <= 0:
        raise RuntimeError(f"bad size {w}x{h}")

    hdc = user32.GetDC(0)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    gdi32.SelectObject(mem, bmp)
    user32.PrintWindow(hwnd, mem, 2)

    bi = BITMAPINFOHEADER()
    bi.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0

    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(0, hdc)

    rows = []
    for y in range(h):
        row = buf.raw[y * w * 4:(y + 1) * w * 4]
        rgba = bytearray(w * 4)
        for x in range(w):
            b, g, rr, _a = row[x * 4:x * 4 + 4]
            rgba[x * 4 + 0] = rr
            rgba[x * 4 + 1] = g
            rgba[x * 4 + 2] = b
            rgba[x * 4 + 3] = 255
        rows.append(b"\x00" + bytes(rgba))

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)
    return w, h


def main(argv):
    out = os.path.join(REPO, "artifacts", "imgui_menu.png")
    wait = 8.0
    for i, a in enumerate(argv):
        if a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
        elif a == "--wait" and i + 1 < len(argv):
            wait = float(argv[i + 1])

    dpi_aware()

    exe = os.path.join(REPO, "artifacts", "_probe", "d3d11_host.exe")
    dll = os.path.join(REPO, "artifacts", "proxy", "hid.dll")
    res = os.path.join(REPO, "artifacts", "_probe", "imgui_capture.txt")
    for p in (exe, dll):
        if not os.path.exists(p):
            print(f"ERROR: missing {p}")
            return 2

    # Host renders ~1 frame per 16ms; give it enough frames to reach FIRST DRAW.
    proc = subprocess.Popen([exe, dll, "400", res],
                            cwd=os.path.dirname(exe))
    try:
        time.sleep(wait)
        wins = find_window("R3nz D3D11 Host")
        if not wins:
            print("ERROR: host window not found")
            return 3
        hwnd, title = wins[0]
        w, h = grab(hwnd, out)
        print(f"captured {w}x{h} from {title!r} -> {out}")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except Exception:
            proc.kill()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
