"""screenshot_window.py -- capture a window to PNG so UI changes can be eyeballed.

WHY
    Styling changes to a Win32 owner-drawn window cannot be verified from source.
    Rounded corners, brightness separation, hover state and text baselines are all
    things you have to *see*. This grabs the window by title and writes a PNG.

USAGE
    python tools/diagnostics/screenshot_window.py --title "R3nzSkin" --out shot.png
        [--launch "path\to\R3nzSkin.exe"] [--wait 2.5]

NOTES
    Uses PrintWindow with PW_RENDERFULLCONTENT so owner-drawn content is captured
    even when the window is partially occluded.
"""

import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32


def find_window(title_substr):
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
        if title_substr.lower() in buf.value.lower():
            found.append((hwnd, buf.value))
        return True

    user32.EnumWindows(cb, 0)
    return found


def capture(hwnd, out_path):
    rect = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    w = rect.right - rect.left
    h = rect.bottom - rect.top
    if w <= 0 or h <= 0:
        raise RuntimeError(f"bad window size {w}x{h}")

    hdc_screen = user32.GetDC(0)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_screen)
    hbmp = gdi32.CreateCompatibleBitmap(hdc_screen, w, h)
    gdi32.SelectObject(hdc_mem, hbmp)

    # PW_RENDERFULLCONTENT = 2 -- required for owner-drawn / DWM-composited content
    ok = user32.PrintWindow(hwnd, hdc_mem, 2)

    # BITMAPINFOHEADER + BGRA buffer
    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [
            ("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
            ("biPlanes", wt.WORD), ("biBitCount", wt.WORD),
            ("biCompression", wt.DWORD), ("biSizeImage", wt.DWORD),
            ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
            ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD),
        ]

    bi = BITMAPINFOHEADER()
    bi.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.biWidth = w
    bi.biHeight = -h          # top-down
    bi.biPlanes = 1
    bi.biBitCount = 32
    bi.biCompression = 0      # BI_RGB

    buf = ctypes.create_string_buffer(w * h * 4)
    got = gdi32.GetDIBits(hdc_mem, hbmp, 0, h, buf, ctypes.byref(bi), 0)

    gdi32.DeleteObject(hbmp)
    gdi32.DeleteDC(hdc_mem)
    user32.ReleaseDC(0, hdc_screen)

    if got == 0:
        raise RuntimeError("GetDIBits returned 0 rows")

    # Write PNG without Pillow: use the bundled python-docx? No -- emit BMP then
    # let a tiny PNG encoder handle it via zlib (stdlib).
    import struct
    import zlib

    rows = []
    for y in range(h):
        row = buf.raw[y * w * 4:(y + 1) * w * 4]
        # BGRA -> RGBA
        rgba = bytearray(w * 4)
        for x in range(w):
            b, g, r, a = row[x * 4:x * 4 + 4]
            rgba[x * 4 + 0] = r
            rgba[x * 4 + 1] = g
            rgba[x * 4 + 2] = b
            rgba[x * 4 + 3] = 255
        rows.append(b"\x00" + bytes(rgba))   # filter type 0

    raw = b"".join(rows)

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")

    open(out_path, "wb").write(png)
    return w, h, ok


def main(argv):
    title = "R3nzSkin"
    out = None
    launch = None
    wait = 2.5
    for i, a in enumerate(argv):
        if a == "--title" and i + 1 < len(argv):
            title = argv[i + 1]
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
        elif a == "--launch" and i + 1 < len(argv):
            launch = argv[i + 1]
        elif a == "--wait" and i + 1 < len(argv):
            wait = float(argv[i + 1])

    out = out or "shot.png"

    # 【2026-12-05 关键】本脚本必须自己也是 DPI 感知的。
    #
    # 否则 GetWindowRect / PrintWindow 拿到的是被 Windows 虚拟化后的坐标：
    # 目标窗口实际客户区 510x294（DPI 120，per-monitor v2），
    # 而非 DPI 感知的观察者看到的是 408x235（510*96/120）。
    #
    # 这曾经导致连续几轮"改了布局没效果"的误判 —— 窗口一直是对的，
    # 是测量工具在骗人。
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(2)   # PER_MONITOR
    except Exception:
        try:
            ctypes.windll.user32.SetProcessDPIAware()
        except Exception:
            pass

    proc = None
    if launch:
        proc = subprocess.Popen([launch], cwd=None)
        time.sleep(wait)

    wins = find_window(title)
    if not wins:
        print(f"ERROR: no visible window matching {title!r}")
        if proc:
            proc.terminate()
        return 2

    hwnd, real_title = wins[0]
    print(f"window: {real_title!r}  hwnd={hwnd}")
    try:
        w, h, ok = capture(hwnd, out)
        print(f"captured {w}x{h} PrintWindow={ok} -> {out}")
    finally:
        if proc:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except Exception:
                proc.kill()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
