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

## ⚠️ 先读这一段

**本项目处于「代码链路已打通、运行时尚未验证」的状态。**

- ✅ 能编译出 x64 的 DLL 与注入器
- ✅ 注入器的导入表符合设计（只用 `SetWindowsHookEx`，无跨进程内存读写）
- ⬜ **在真实对局中能否成功注入、能否换肤，尚未验证**

完整状态见 [docs/01-项目概述.md](docs/01-项目概述.md)，未验证项清单见 [docs/08-未验证事项与排查.md](docs/08-未验证事项与排查.md)。

**风险自负**：本项目通过把非官方 DLL 映射进游戏进程来实现换肤。这在腾讯 ACE 的检测范围内，**无法保证不被封号**。建议只用小号测试，并且在你能够承受损失的账号与机器上使用。

---

## 这个项目能做什么

- 在自己屏幕上显示客户端已拥有但你没有的皮肤
- 支持英雄、小兵、防御塔、饰品、野怪（⬜ 待验证）

**做不到**：
- 让其他玩家看到你的皮肤（只改本机显示）
- 解锁或拥有皮肤（服务端不受影响）

---

## 环境要求

| 项 | 要求 |
|---|---|
| 操作系统 | Windows 10 / 11 **x64** |
| Visual Studio | **2026**（18.x），需「使用 C++ 的桌面开发」工作负载 |
| 平台工具集 | **v145**（VS2026 不提供 v143） |
| Windows SDK | 10.0.26100 或更新 |
| Python | 3.9+（仅工具脚本需要，非必需） |
| 游戏 | 英雄联盟国服，可正常运行 |

> 💡 为什么必须 v145：Visual Studio 2026 移除了 v143 工具集。详见 [docs/03-构建与编译.md](docs/03-构建与编译.md)。

---

## 构建

### 1. 编译 DLL

```powershell
$v = "C:\Program Files\Microsoft Visual Studio\18\Community"   # 按实际安装路径改
$root = (Get-Location).Path

& "$v\MSBuild\Current\Bin\MSBuild.exe" `
    /nologo /p:Platform=x64 /p:Configuration=ChinaServer /m /v:m `
    /p:OutDir="$root\artifacts\p3-injector\" `
    "$root\R3nzSkin\R3nzSkin.vcxproj"
```

产物：`artifacts\p3-injector\R3nzSkin.dll`

### 2. 编译注入器

```powershell
$v = "C:\Program Files\Microsoft Visual Studio\18\Community"
$root = (Get-Location).Path

cmd /c "`"$v\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && `
        cd /d `"$root\tools\injector`" && `
        cl /nologo /utf-8 /std:c++17 /O2 /EHsc /Fe:`"$root\artifacts\p3-injector\R3nzSkin_Injector.exe`" injector.cpp"
```

产物：`artifacts\p3-injector\R3nzSkin_Injector.exe`

> ⚠️ **`/utf-8` 是必需的**：源码含中文注释，MSVC 默认按 GBK 解析会导致大量语法错误，且报错会指向 `d3d11.h` 等系统头，极难排查。原因见 [docs/05-问题与修复记录.md](docs/05-问题与修复记录.md) 的 #9。

### 3. 校验产物

```powershell
python tools\pe_probe\pe_probe.py artifacts\p3-injector\R3nzSkin.dll
# 期望看到：架构: x64 (0x8664)   类型: DLL

python tools\pe_probe\dll_import_probe.py artifacts\p3-injector\R3nzSkin_Injector.exe
# 期望看到：[YES] SetWindowsHookEx
#           [ no] ReadProcessMemory / WriteProcessMemory / CreateRemoteThread
```

---

## 运行

> 顺序很重要：**先启动注入器，再启动游戏**。反了本局无效，需退出游戏重来。

1. 双击 `R3nzSkin_Injector.exe`，UAC 点「是」
2. 启动游戏，进入任意对局（训练模式即可）
3. 等待注入器打印 `注入成功`
4. 游戏内按 `Insert` 尝试打开菜单

完整步骤与预期输出见 [docs/06-交付与使用.md](docs/06-交付与使用.md)。

**换肤怎么操作**（菜单结构、快捷切肤、为什么可能没效果）见 [docs/10-注入后如何换肤.md](docs/10-注入后如何换肤.md)。

### 调试入口

| 想知道 | 看哪里 |
|---|---|
| 注入是否成功 | 注入器控制台输出 |
| 特征码是否命中 | `%TEMP%\r3nz_sig.log` |
| 日志字段含义 | [docs/07-日志说明.md](docs/07-日志说明.md) |
| 出错了怎么办 | [docs/08-未验证事项与排查.md](docs/08-未验证事项与排查.md) 的排查表 |
| 只想看会注入到哪 | `R3nzSkin_Injector.exe --probe` |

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
├── R3nzSkin_Injector/        原 C++/CLI WinForms 注入器
│                             ⚠️ 当前无法构建（MSB3821），保留作参考
│
├── tools/
│   ├── injector/             ★ 实际使用的注入器（纯 C++ 控制台）
│   ├── sigcheck/             离线特征码校验（C++ + Python 双实现）
│   ├── pe_probe/             PE 结构/导入表/manifest/内嵌PE 分析
│   └── dump_module/          进程保护诊断（不含 dump 功能）
│
├── docs/                     完整开发文档（从 01 开始读）
├── artifacts/                构建产物与阶段记录（二进制不入库）
└── R3nzSkin.sln              VS 解决方案
```

### 从哪里开始读

- **想接手开发** → [docs/01-项目概述](docs/01-项目概述.md) → [02 架构与设计决策](docs/02-架构与设计决策.md) → [08 未验证事项](docs/08-未验证事项与排查.md)
- **想核对结论是否可信** → [docs/04-验证记录](docs/04-验证记录.md)（M/S/D/R 证据分级）
- **想知道有哪些坑** → [docs/05-问题与修复记录](docs/05-问题与修复记录.md)
- **完整文档索引** → [docs/README.md](docs/README.md)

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

详细论证见 [docs/02-架构与设计决策.md](docs/02-架构与设计决策.md) 与 [docs/结论-外部读取不可行.md](docs/结论-外部读取不可行.md)。

---

## 参考的项目

本项目的架构与国服适配方案参考了以下两个开源项目。**未复制它们的代码**，具体参考点与对应提交哈希记录在 [docs/外部参考资料索引.md](docs/外部参考资料索引.md)。

| 项目 | 许可证 | 参考了什么 |
|---|---|---|
| [R3nzTheCodeGOD/R3nzSkin](https://github.com/R3nzTheCodeGOD/R3nzSkin) | MIT | **本项目的母体**，代码基础 |
| [hydy100/R3nzSkin](https://github.com/hydy100/R3nzSkin) | MIT | 国服/外服特征码差异、结构体布局随版本变动 |
| [Vinnnnnci/VinciSkin](https://github.com/Vinnnnnci/VinciSkin) | GPL-3.0 | 注入宿主选线程判据、国服注册表发现安装路径。**未使用其代码，未引入其闭源 DLL** |

另对本机一个第三方换肤工具（`LOL动态特效换肤16.23.exe`）做过**只读的导入表分析**，用于确认可行路线。未反编译、未使用其任何内容。

---

## 许可证

[MIT](LICENSE) —— 与上游 R3nzSkin 一致。

原始版权归 R3nzTheCodeGOD 与 B3akers 所有，本仓库的国服适配部分在此基础上修改。

---

## 免责声明

本项目仅供技术学习与研究。使用本项目可能违反游戏用户协议，并可能导致账号被封禁。作者不对任何直接或间接后果负责。是否使用、用哪个账号使用，由你自行判断。
