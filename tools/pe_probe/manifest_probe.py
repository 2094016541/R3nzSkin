#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
manifest_probe.py —— 只读提取 PE 内嵌 manifest 的 requestedExecutionLevel

回答 Q11 的静态部分：exe 是否声明"必须以管理员运行"。
注意：manifest 声明 != 运行时实际完整性级别。ACE 可能另行提权，
      最终结论仍需在游戏运行时用 Process Explorer 确认。

用法：python manifest_probe.py <exe>
"""

import re
import struct
import sys


def sections(buf):
    if buf[0:2] != b"MZ":
        return []
    e = struct.unpack_from("<I", buf, 0x3C)[0]
    if buf[e:e + 4] != b"PE\0\0":
        return []
    fh = e + 4
    n = struct.unpack_from("<H", buf, fh + 2)[0]
    opt_size = struct.unpack_from("<H", buf, fh + 16)[0]
    base = fh + 20 + opt_size
    out = []
    for i in range(n):
        p = base + i * 40
        if p + 40 > len(buf):
            break
        name = buf[p:p + 8].split(b"\x00", 1)[0].decode("latin-1", "replace")
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", buf, p + 8)
        out.append((name, vaddr, vsize, rptr, rsize))
    return out


def find_manifest(buf):
    """在 .rsrc 里找 RT_MANIFEST(24)，返回 bytes。"""
    for name, vaddr, vsize, rptr, rsize in sections(buf):
        if name.lower() not in (".rsrc", ".ace"):
            continue
        body = buf[rptr:rptr + rsize]
        if not body:
            continue
        for m in re.finditer(rb"<\?xml[^>]{0,200}\?>", body):
            start = m.start()
            tail = body[start:start + 20000]
            end = tail.find(b"</assembly>")
            if end != -1:
                return tail[:end + len(b"</assembly>")]
    # 退化：全文搜 assembly
    for m in re.finditer(rb"<\?xml[^>]{0,200}\?>.{0,20000}?</assembly>", buf, re.S):
        return m.group(0)
    return None


def main() -> int:
    path = sys.argv[1]
    buf = open(path, "rb").read()
    man = find_manifest(buf)

    print(f"文件: {path}")
    if not man:
        print("结果: 未找到内嵌 manifest")
        print("含义: 该 exe 未声明 requestedExecutionLevel，默认 asInvoker（不强制提权）")
        return 0

    text = man.decode("utf-8", "replace")
    print(f"manifest 长度: {len(man)} 字节")

    lv = re.search(r"requestedExecutionLevel\s+level\s*=\s*\"([^\"]+)\"", text)
    ui = re.search(r"requestedExecutionLevel[^>]*uiAccess\s*=\s*\"([^\"]+)\"", text)

    if lv:
        level = lv.group(1)
        print(f"requestedExecutionLevel: {level}")
        meaning = {
            "asInvoker": "不请求提权，继承启动者完整性级别",
            "highestAvailable": "请求当前用户可得的最高级别（管理员组则提权）",
            "requireAdministrator": "强制以管理员运行（High 完整性）",
        }.get(level, "未知取值")
        print(f"含义: {meaning}")
    else:
        print("requestedExecutionLevel: 未声明（等价 asInvoker）")

    if ui:
        print(f"uiAccess: {ui.group(1)}")

    for tag in ("dpiAware", "longPathAware", "supportedOS"):
        if tag in text:
            print(f"manifest 含 {tag}")

    indep = "Microsoft.Windows.Common-Controls" in text
    print(f"引用 Common-Controls: {indep}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
