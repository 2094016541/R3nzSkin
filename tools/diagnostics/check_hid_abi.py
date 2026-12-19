#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""check_hid_abi.py -- 机械核对 hid_proxy.cpp 的转发声明与 SDK 头文件原型。

背景（2026-12-19）：v1.3.1 的 hid_proxy.cpp 里有 11 个 HidP_* 转发函数
参数个数/顺序与 SDK 原型不一致（例如 HidP_GetUsagesEx 真实有 7 个参数，
代理只声明了 5 个）。包装层会把栈上的垃圾值传给真正的系统 hid.dll，
任何调用方（游戏输入栈、ACE 的 HID 探测）都会拿到错误结果甚至内存被写坏。

本脚本做两件事：
  1. 从 Windows SDK 的 shared/hidsdi.h、shared/hidpi.h 解析全部导出原型
  2. 解析 tools/proxy/hid_proxy.cpp 中的 FWD_* 声明，逐个比较：
       - 参数个数
       - 每个参数的 ABI 形状（指针 / 1 / 2 / 4 字节整数）
     返回类型只区分 BOOL/NT/VOID/ULONG 类，HidD_Hello SDK 未声明单独白名单。

退出码 0 = 全部一致；1 = 有差异。
"""
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROXY = ROOT / "tools" / "proxy" / "hid_proxy.cpp"

# SDK 未声明、但系统 hid.dll 实际导出的函数（按既有实现记录）
UNCHECKED = {"HidD_Hello": 2}


def find_sdk_shared():
    roots = []
    for env in ("WindowsSdkDir", "ProgramFiles(x86)", "ProgramFiles"):
        v = os.environ.get(env)
        if v:
            roots.append(Path(v) / "Windows Kits" / "10" / "Include")
    roots += [Path(r"D:\Windows Kits\10\Include"), Path(r"C:\Program Files (x86)\Windows Kits\10\Include")]
    for r in roots:
        if r.is_dir():
            vers = sorted([p for p in r.iterdir() if p.is_dir()], reverse=True)
            for v in vers:
                s = v / "shared"
                if (s / "hidpi.h").exists() and (s / "hidsdi.h").exists():
                    return s
    raise SystemExit("SDK shared headers (hidpi.h/hidsdi.h) not found")


def strip_comments(t):
    t = re.sub(r"/\*.*?\*/", " ", t, flags=re.S)
    t = re.sub(r"//[^\n]*", " ", t)
    return t


def strip_annotations(s):
    """去掉 SAL 注解（_In_、_Out_writes_to_(...) 等，支持括号嵌套）。"""
    s = " ".join(s.split())
    # 反复删除形如 _Name(...) 或 _Name 的宏
    prev = None
    while prev != s:
        prev = s
        # 括号最多嵌套两层
        s = re.sub(r"_[A-Za-z][A-Za-z0-9_]*\(\s*(?:[^()]|\([^()]*\))*\)", " ", s)
        s = re.sub(r"\b_[A-Za-z][A-Za-z0-9_]*\b", " ", s)
    s = re.sub(r"\b(const|__drv_[A-Za-z0-9_]+)\b", " ", s)
    return " ".join(s.split())


def split_args(s):
    parts, cur, depth = [], "", 0
    for ch in s:
        if ch == "," and depth == 0:
            parts.append(cur.strip()); cur = ""
        else:
            cur += ch
            if ch == "(": depth += 1
            elif ch == ")": depth -= 1
    if cur.strip():
        parts.append(cur.strip())
    return parts


def abi_shape(arg):
    """把一个参数声明归类到 ABI 形状：ptr / 1 / 2 / 4。

    输入若带参数名（"ULONG ReportLength" / "PHIDP_CAPS Capabilities"），
    去掉最后一个标识符（参数名）再判类型。
    """
    a = strip_annotations(arg)
    if "*" in a or re.search(
        r"\b(HANDLE|PVOID|PCHAR|PUSHORT|PULONG|PLONG|LPGUID|LP\w+|PH\w+|PUSAGE|PUSAGE_AND_PAGE)\b", a):
        return "ptr"
    toks = a.replace("enum ", "").split()
    if len(toks) >= 2:
        toks = toks[:-1]       # 去掉参数名
    t = " ".join(toks)
    if t in ("BOOLEAN", "UCHAR", "BYTE", "unsigned char", "char"):
        return "1"
    if t in ("USHORT", "USAGE", "WCHAR", "unsigned short", "short"):
        return "2"
    if t in ("ULONG", "LONG", "DWORD", "int", "unsigned", "long", "unsigned long",
             "HIDP_REPORT_TYPE", "HIDP_KEYBOARD_DIRECTION"):
        return "4"
    return "?:" + t


def parse_sdk(headers):
    text = "\n".join(strip_comments(h.read_text(encoding="utf-8", errors="ignore")) for h in headers)
    text = "\n".join(l for l in text.splitlines() if not l.lstrip().startswith("#"))
    out = {}
    pat = re.compile(r"\b(NTSTATUS|BOOLEAN|ULONG|VOID|void)\s+__stdcall\s+(Hid[PD]_[A-Za-z0-9_]+)\s*\(")
    for m in pat.finditer(text):
        ret, name = m.group(1), m.group(2)
        i = m.end(); depth = 1
        while i < len(text) and depth > 0:
            if text[i] == "(": depth += 1
            elif text[i] == ")": depth -= 1
            i += 1
        args = text[m.end():i - 1]
        # 必须先去掉 SAL 注解再按逗号切分：_Out_writes_to_(*Len,*Len) 里带逗号
        raw = split_args(strip_annotations(args))
        out[name] = (ret, raw)
    return out


def parse_proxy(path=PROXY):
    src = Path(path).read_text(encoding="utf-8")
    out = {}
    for m in re.finditer(r"^FWD_(BOOL|NT|VOID|ULONG)\(\s*(\w+),\s*\(([^)]*)\)", src, flags=re.M):
        kind, name, args = m.group(1), m.group(2), m.group(3)
        out[name] = (kind, [a.strip() for a in args.split(",") if a.strip()])
    return out


def main():
    shared = find_sdk_shared()
    sdk = parse_sdk([shared / "hidsdi.h", shared / "hidpi.h"])
    proxy_path = Path(sys.argv[1]) if len(sys.argv) > 1 else PROXY
    ours = parse_proxy(proxy_path)
    problems = []
    checked = 0
    for name, (kind, args) in sorted(ours.items()):
        if name in UNCHECKED:
            if len(args) != UNCHECKED[name]:
                problems.append("%s: SDK 无声明，但参数数 %d != 约定 %d" % (name, len(args), UNCHECKED[name]))
            continue
        if name not in sdk:
            problems.append("%s: SDK 头文件里找不到原型" % name)
            continue
        checked += 1
        ret, sargs = sdk[name]
        if len(sargs) != len(args):
            problems.append("%s: 参数个数 代理=%d SDK=%d" % (name, len(args), len(sargs)))
            continue
        sshape = [abi_shape(a) for a in sargs]
        oshape = [abi_shape(a) for a in args]
        if sshape != oshape:
            problems.append("%s: ABI 形状不一致\n    代理=%s\n    SDK =%s" % (name, oshape, sshape))
    # 注：SDK 头文件还声明了系统 hid.dll 并不导出的函数（如 HidP_GetButtonArray），
    # 不能拿"SDK 有而代理没有"当错误；导出集合的完整性由 pe_exports.py 与
    # System32\hid.dll 对比（两者都是 44 个）。这里只检查代理里每个转发的原型。

    print("sdk headers : %s" % shared)
    print("proxy decls : %d   checked against SDK: %d   whitelist: %d" % (len(ours), checked, len(UNCHECKED)))
    if problems:
        print("FAIL: %d problem(s)" % len(problems))
        for p in problems:
            print("  - " + p)
        return 1
    print("OK: all %d checked HidD_*/HidP_* signatures match SDK prototypes (arg count + ABI shape)" % checked)
    return 0


if __name__ == "__main__":
    sys.exit(main())
