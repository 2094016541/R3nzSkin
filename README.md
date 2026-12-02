# R3nzSkin

<div align="center">
**英雄联盟 · 国服换肤工具（本地显示）**
<br>
基于 [R3nzTheCodeGOD/R3nzSkin](https://github.com/R3nzTheCodeGOD/R3nzSkin) 的二次开发

[![C++](https://img.shields.io/badge/Language-C%2B%2B-f34b7d)]()
[![x64](https://img.shields.io/badge/Arch-x64-red)]()
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11-0078d7)]()
[![License](https://img.shields.io/badge/License-MIT-blue)]()

</div>

---



**风险自负**：本项目通过把非官方 DLL 映射进游戏进程来实现换肤。这在腾讯 ACE 的检测范围内，**无法保证不被封号**。建议只用小号测试，并且在你能够承受损失的账号与机器上使用。

---

## 这个项目能做什么

- 在自己屏幕上显示客户端已拥有但你没有的皮肤
- 支持英雄、小兵、防御塔、饰品、野怪（⬜ 待验证）

**做不到**：
- 让其他玩家看到你的皮肤（只改本机显示）
- 解锁或拥有皮肤（服务端不受影响）

---

## 运行

> 顺序很重要：**先启动注入器，再启动游戏**。反了本局无效，需退出游戏重来。

1. 双击 `R3nzSkin_Injector.exe`，UAC 点「是」
2. 启动游戏，进入任意对局（训练模式即可）
3. 等待注入器打印 `注入成功`
4. 游戏内按 `Insert` 尝试打开菜单

---

## 目录说明

```
.
├── R3nzSkin/                 被注入的 DLL 工程（MSVC vcxproj）
│   ├── SDK/                  游戏对象内存布局
│   ├── imgui/                内嵌的 Dear ImGui（MIT，源码）
│   ├── json/json.hpp         内嵌的 nlohmann/json（MIT，单头）
│   ├── memory.cpp/.hpp       特征码扫描 + 偏移解析
│   ├── hook_entry.cpp        SetWindowsHookEx 回调入口（本项目新增）
│   ├── Hooks.cpp             DX11 vtable 挂钩 + 换肤业务
│   └── GUI.cpp               ImGui 界面
│
├── tools/
│   ├── injector/             ★ 实际使用的注入器（纯 C++ 控制台）
│   ├── diagnostics/          只读诊断面板（不注入，见下）
│   ├── sigcheck/             离线特征码校验（C++ + Python 双实现）
│   ├── pe_probe/             PE 结构/导入表/manifest/内嵌PE 分析
│   └── dump_module/          进程保护诊断（不含 dump 功能）
│
├── artifacts/                构建产物（二进制不入库）
└── R3nzSkin.sln              VS 解决方案
```

---

## 诊断工具

`tools/diagnostics/r3nz_diag.py` 是一个**只读**诊断面板：不注入、不挂钩、不写任何进程内存。

```powershell
python tools\diagnostics\r3nz_diag.py          # 终端输出
python tools\diagnostics\r3nz_diag.py --gui    # 图形界面
python tools\diagnostics\r3nz_diag.py --save   # 另存为文本
```

它检查七项：

| 检查项 | 用途 |
|---|---|
| 当前会话是否管理员 | 游戏是 High 完整性，非管理员无法注入 |
| 游戏进程 | 是否在跑、几个实例 |
| 游戏完整性级别 | 判断注入器要不要提权 |
| 外部读内存 | 验证 ACE 是否拦截（本项目结论：被拒） |
| 注入器 / DLL | 是否存在、架构是否正确 |
| 注册表 `Tencent\LOL` | 注入器用它兜底解析 DLL 路径 |
| 扫描日志 | `%TEMP%\r3nz_sig.log` 是否存在、摘要 |

**它不会帮你注入。** 注入仍需运行 `R3nzSkin_Injector.exe`。

---

## 技术路线为什么是这样

普通的内存读取方案在国服走不通 —— 实测表明 ACE 会拦掉跨进程读内存：

```
OpenProcess(ALL_ACCESS)      → 成功
ProtectionLevel              → None（不是 PPL）
kernel32!ReadProcessMemory   → Win32=5
ntdll!NtReadVirtualMemory    → NTSTATUS=0xC0000022 (STATUS_ACCESS_DENIED)
```

因此本项目改用 **`SetWindowsHookEx`**：让系统把 DLL 映射进游戏进程，**在进程内部**读自己的内存。

这也解释了为什么本项目**不需要**先抓 dump 再提特征码 —— 那是行不通的路线，已废弃。

---

## 参考的项目

本项目的架构与国服适配方案参考了以下两个开源项目。**未复制它们的代码**。

| 项目 | 许可证 | 参考了什么 |
|:-:|:-:|:-:|
| [R3nzTheCodeGOD/R3nzSkin](https://github.com/R3nzTheCodeGOD/R3nzSkin) | MIT | **本项目的母体**，代码基础 |
| [hydy100/R3nzSkin](https://github.com/hydy100/R3nzSkin) | MIT | 国服/外服特征码差异、结构体布局随版本变动 |

---

## 许可证

[MIT](LICENSE) —— 与上游 R3nzSkin 一致。

原始版权归 R3nzTheCodeGOD 与 B3akers 所有，本仓库的国服适配部分在此基础上修改。

---

## 免责声明

本项目仅供技术学习与研究。使用本项目可能违反游戏用户协议，并可能导致账号被封禁。作者不对任何直接或间接后果负责。是否使用、用哪个账号使用，由你自行判断。
