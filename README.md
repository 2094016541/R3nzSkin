<div align="center">

# R3nzSkin

**英雄联盟 · 国服换肤工具**<br>
基于 [R3nzTheCodeGOD/R3nzSkin](https://github.com/R3nzTheCodeGOD/R3nzSkin) 的二次开发

![C++](https://img.shields.io/badge/Language-C%2B%2B-f34b7d)
![x64](https://img.shields.io/badge/Arch-x64-red)
![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11-0078d7)
![License](https://img.shields.io/badge/License-MIT-blue)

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

## 使用方式

本项目提供两条路径。**仓库本身只包含源码，不含预编译的二进制文件**，所以想直接用需要走第二条。

| 方式 | 适合 | 前置 |
|---|---|---|
| [一、从源码构建使用](#一从源码构建使用) | 想自己编译、或要改代码 | 装 Visual Studio 2026 |
| [二、使用 release 包](#二使用-release-包) | 只想换肤 | 下载作者发布的 release |

两条路径的**运行步骤相同**，区别只在二进制从哪来。完整操作见 [运行步骤](#运行步骤)。

---

## 运行步骤

> 顺序很重要：**先启动注入器，再启动游戏**。反了本局无效，需退出游戏重来。

无论二进制来自源码构建还是 release 包，操作都是这四步：

1. 以管理员身份启动 `R3nzSkin_Injector.exe`（双击后 UAC 点「是」）。
2. 正常启动英雄联盟，进入任意对局。
3. 等待注入器打印 `DLL 初始化完成` 与 `注入成功`。
4. 游戏内按 `Insert` 打开菜单，在 `Local Player` → `Current Skin` 选皮肤。

---

## 一、从源码构建使用

仓库**不含** `R3nzSkin.dll` 与 `R3nzSkin_Injector.exe`，需要自己编译。

### 快速方式：一条命令

```cmd
build.bat
```

它会自动完成：找 Visual Studio → 校验 v145 工具集 → 编 DLL → 编注入器 → 校验产物。
产物统一输出到 `artifacts\`。

> `artifacts/` 是**本地输出目录**，已加入 `.gitignore`。仓库里不包含它，
> clone 下来后该目录不存在，首次构建时自动创建。

| 命令 | 作用 |
|---|---|
| `build.bat` | 构建，默认 `ChinaServer` + x64 |
| `build.bat RiotGamesServers` | 构建外服配置 |
| `build.bat check` | 只做环境检查，不构建 |
| `build.bat clean` | 清理产物与中间文件 |

**后续改动只需重跑 `build.bat`。**

### 手动方式

1. 克隆仓库并进入目录。
   ```bash
   git clone https://github.com/2094016541/R3nzSkin.git
   cd R3nzSkin
   ```
   
2. 安装 Visual Studio 2026，勾选「使用 C++ 的桌面开发」+「MSVC v145」+「Windows 11 SDK 10.0.26100」。
   
3. 编译 DLL。
   ```powershell
   $v = "C:\Program Files\Microsoft Visual Studio\18\Community"
   $root = (Get-Location).Path
   & "$v\MSBuild\Current\Bin\MSBuild.exe" `
       /nologo /p:Platform=x64 /p:Configuration=ChinaServer /m /v:m `
       /p:OutDir="$root\artifacts" `
       "$root\R3nzSkin\R3nzSkin.vcxproj"
   ```
   > ⚠️ `OutDir` **不能带末尾反斜杠**。写 `...\artifacts\"` 会让引号被转义，MSBuild 报 `MSB4184: 路径中具有非法字符`。

4. 编译注入器。
   ```powershell
   $v = "C:\Program Files\Microsoft Visual Studio\18\Community"
   $root = (Get-Location).Path
   cmd /c "`"$v\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && `
           cd /d `"$root\tools\injector`" && `
           rc /nologo /I res /fo injector.res injector.rc && `
           cl /nologo /utf-8 /std:c++17 /O2 /EHsc /Fe:`"$root\artifacts\R3nzSkin_Injector.exe`" injector.cpp injector.res"
   ```
   > `rc` 那一步不能省，否则 exe 没有图标和版本信息。
   > 若报 `RC1015: cannot open include file 'resource.h'`，说明漏了 `/I res`。
   > 若报 `LNK1104: 无法打开文件`，说明上一次的 exe 还在运行，先关掉它。

5. 确认两个文件在同一目录。
   ```powershell
   Get-ChildItem artifacts\R3nzSkin*.dll, artifacts\R3nzSkin_Injector.exe
   ```
   
6. 按 [运行步骤](#运行步骤) 操作。

> ⚠️ **`/utf-8` 是必需的**。源码含中文注释，MSVC 默认按 GBK 解析会报大量语法错误，且报错位置会指向 `d3d11.h` 等系统头。

### 可选：先做只读诊断

不确定环境是否就绪时，运行诊断工具（**它不注入**）：

```powershell
python tools\diagnostics\r3nz_diag.py
```

---

## 二、使用 release 包

| 项 | 状态 |
|---|---|
| 发布平台 | 只有GitHub Releases |
| 下载地址 | （待补充：下载链接） |

### 拿到包之后的操作

1. 解压到任意目录（**不要**解压进游戏安装目录）。
2. 确认这两个文件**在同一目录**。
3. 以管理员身份运行 `R3nzSkin_Injector.exe`。
4. 按 [运行步骤](#运行步骤) 的第 2–4 步操作。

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

## 许可证

[MIT](LICENSE) —— 与上游 R3nzSkin 一致。

原始版权归 R3nzTheCodeGOD 与 B3akers 所有，本仓库的国服适配部分在此基础上修改。

---

## 免责声明

本项目仅供技术学习与研究。使用本项目可能违反游戏用户协议，并可能导致账号被封禁。作者不对任何直接或间接后果负责。是否使用、用哪个账号使用，由你自行判断。
