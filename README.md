<div align="center">

# R3nzSkin

> **【强制规则】任何程序变更，必须在同一次变更中同步修改相关文档。**
> 详见本地开发文档集 `docs/11-变更与文档联动规范.md`。
> 文档滞后即视为该次变更未完成。
>
> 说明：`docs/` 按项目约定不进版本库（见 `.gitignore`），因此下面凡是
> 提到 `docs/xx-*.md` 的地方都是**本地文件引用**，不是可点击的仓库链接。
> 若你刚克隆本仓库，这些文件并不存在——它们只留在开发机上。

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
- 支持英雄、小兵、防御塔、饰品、野怪

**做不到**：

- 让其他玩家看到你的皮肤（只改本机显示）
- 解锁或拥有皮肤（服务端不受影响）

> **国服适配状态**：注入链路已打通（注入器能观测到 DLL 进入游戏进程），
> 但国服特征码尚未补齐，`Ready` 握手仍会超时。
> 也就是说：**DLL 进得去，但还不能可靠换肤**。
> 详见 `docs/06-注入链路排查实录.md` 中「P0-国服特征码-静态分析与结论」一节。

---

## 真机复测（开发者用）

`artifacts\_probe\` 下有两个文件用于一键复测：

| 文件 | 作用 |
|---|---|
| `run_retest.cmd` | **入口**。以管理员身份运行，自动带 `-ExecutionPolicy Bypass` 启动下面的 ps1 |
| `retest_realgame.ps1` | 复测主体：清日志 → 启动注入器 → 提示你进对局 → 收集结果到 `retest_result.txt` |

```cmd
:: 右键 run_retest.cmd -> 以管理员身份运行
:: 或在管理员 cmd 里：
artifacts\_probe\run_retest.cmd
```

> **为什么必须走 `.cmd` 而不是直接运行 `.ps1`**：
> 本机 PowerShell 执行策略是 `RemoteSigned`，未签名脚本会被拒绝加载，
> 报错 `未对文件 … 进行数字签名`（`SecurityError` / `UnauthorizedAccess`）。
> 这个检查发生在**脚本代码执行之前**，所以把 `Set-ExecutionPolicy` 写在 ps1 里是无效的。
> `.cmd` 的做法是在启动参数里给 `-ExecutionPolicy Bypass`——
> **只对那一个 powershell 进程生效，不写注册表、不改系统设置、退出即失效**。

手工执行等价命令：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "artifacts\_probe\retest_realgame.ps1"
```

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
4. 游戏内按 `Insert` 打开菜单，在「全局皮肤」页的「我的皮肤」下拉里选皮肤。

### 菜单结构（界面为中文）

| 标签页 | 内容 |
|---|---|
| **全局皮肤** | **我的皮肤**（当前英雄的全部真实中文皮肤名）、炫彩（有数据时）、小兵皮肤、蓝色方/红色方防御塔皮肤、各类野怪皮肤 |
| **日志** | 运行日志（字体、挂钩、偏移解析结果）。排查问题时先看这里 |
| **其它设置** | 菜单按键、按英雄名/玩家名显示、彩虹文字、快捷换肤及其按键、字体缩放、强制关闭、帧率 |

> 「我的皮肤」下拉的第一项是「默认」，表示恢复该英雄的原始外观。

> **2026-12-06 变更**：原「本人」与「其他英雄」两个标签页已按需求删除。
> 需求是**只改自己的皮肤**，而「全局皮肤」页里的「我的皮肤」就是干这件事的，
> 两个旧页签是重复入口；删掉它们同时去掉了两处会解引用 `heroList` 的地方
> （`heroList` 的特征码在国服 `resolved=0`，本来也用不了）。

### 快捷换肤

默认**开启**，不需要手动勾选：

| 按键 | 作用 |
|---|---|
| `PageUp` | **上一个**皮肤 |
| `PageDown` | **下一个**皮肤 |
| `Insert` | 开/关菜单 |
| `Ctrl+5` | 切换形态（仅部分英雄有：卡特/雷克顿/赏金/拉克丝/娑娜等） |

> **2026-12-06 方向修正**：此前默认绑定写反了（`PageUp` 触发"下一个"），
> 与界面标签「上一个皮肤按键 / 下一个皮肤按键」相互矛盾。
> 现已校正为 `PageUp = 上一个`、`PageDown = 下一个`，
> 并通过 `configVersion` v2 迁移纠正本机已存在的反向配置。
> 按键可在「其它设置」页手动改。

### 换肤生效的判定

选完皮肤后**立刻**看角色模型，不需要重开对局：

| 操作 | 期望 | 若没生效 |
|---|---|---|
| 「全局皮肤」→「我的皮肤」换一个明显不同的皮肤 | 角色模型当场变化 | 看日志有无 `change_skin: writing base_skin.skin`；没有则说明偏移没测出来，看 `stack probe` 行 |
| 「全局皮肤」换小兵/防御塔/野怪 | 下一批刷出的单位使用新皮肤 | 野怪/小兵走 minion 分支，需等单位刷新 |
| `PageUp`/`PageDown` | 不用开菜单即可循环换肤 | 默认已开启；若卡顿或闪退，日志会有 `keydown SEH caught` |

> **判定基准**：真机验证只看 `stack probe: FOUND`（含 `skinOff`）与
> `change_skin: writing base_skin.skin`。
> `self_hook SUCCEEDED` 不代表挂钩生效（要看 `FIRST CALL`），
> `FIRST DRAW` 只说明菜单画出来了，都不等于换肤生效。

> **界面语言**：菜单内所有文字已中文化。窗口标题 `R3nzSkin`、
> 页脚版权行、以及 ImGui 内部标识符保留英文，属有意为之。
> 字体链会自动加载 `msyh.ttc`（微软雅黑）渲染中文，无需手动装字体。
> 若某处显示成方块，说明该字不在字体图集里。

> **2026-12-04 修复**：饰品、小兵、野怪、快捷换肤这几个入口此前**改了不生效**——
> 因为 `Hooks::init()` 里的下发逻辑被 `std::call_once` 限制成"全进程只做一次"，
> 而 `Hooks::requestForceApply()` 写了却没有任何调用点。
> 现在已改为由 `forceApply` 显式驱动，并在 GUI 的每个选择点与快捷换肤键上都补了调用。
> 详见 `docs/05-问题与修复记录.md` 的 #14 条目。

> **2026-12-06 定论（有字节证据）**：`CharacterDataStack` 在 **`player+0x3648`**，
> `base_skin.model` 在块内 **`+0x18`**，`skin` 在 **`+0x38`**，`gear` 在 **`+0x9C`**。
> **SDK 声明的布局完全正确。**
>
> 此前多轮"布局与 SDK 不同"的判断都是**测量方法的产物**：旧的探针只在一张
> 固定的候选偏移表里试，而扫描自低向高取第一个命中，于是"偏移"与"基址"
> 互相抵消 —— 得到的解自洽但不唯一。详见 `docs/22`。
>
> 现在改用结构自洽校验：vector 三指针 + AString（长度/容量/命中英雄名）+
> skin 范围 + gear 范围，四项同时成立才算命中。离线可用
> `tools/diagnostics/verify_stack_layout_offline.py` 复现。
>
> **现有链路**：`player+0x3648` → `+0x18` AString → `+0x20` skin 写入 → `update(true)`。
> 写入位置已证实；唯一未验证的一环是 `update(true)` 是否真的重建材质。

---

## 一、从源码构建使用

仓库**不含** `R3nzSkin.dll` 与 `R3nzSkin_Injector.exe`，需要自己编译。

### 快速方式：一条命令

```cmd
build.bat
```

它会自动完成：找 Visual Studio → 校验 v145 工具集 → 编 DLL → 编注入器 → 校验产物。
产物统一输出到 `artifacts\`。

| 命令 | 作用 |
|---|---|
| `build.bat` | 构建，默认 `ChinaServer` + x64 |
| `build.bat RiotGamesServers` | 构建外服配置 |
| `build.bat check` | 只做环境检查，不构建 |
| `build.bat clean` | 清理产物与中间文件 |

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
   >
   > `C:\Program Files\Microsoft Visual Studio\18\Community` 换成你自己的目录
   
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
   >
   > `C:\Program Files\Microsoft Visual Studio\18\Community` 换成你自己的目录
   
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
|:-:|:-:|
| 当前会话是否管理员 | 游戏是 High 完整性，非管理员无法注入 |
| 游戏进程 | 是否在跑、几个实例 |
| 游戏完整性级别 | 判断注入器要不要提权 |
| 外部读内存 | 验证 ACE 是否拦截（本项目结论：被拒） |
| 注入器 / DLL | 是否存在、架构是否正确 |
| 注册表 `Tencent\LOL` | 注入器用它兜底解析 DLL 路径 |
| 扫描日志 | `%TEMP%\r3nz_sig.log` 是否存在、摘要 |

**它不会帮你注入。** 注入仍需运行 `R3nzSkin_Injector.exe`。

---

## 许可证

[MIT](LICENSE) —— 与上游 R3nzSkin 一致。

原始版权归 R3nzTheCodeGOD 与 B3akers 所有，本仓库的国服适配部分在此基础上修改。

---

## 免责声明

本项目仅供技术学习与研究。使用本项目可能违反游戏用户协议，并可能导致账号被封禁。作者不对任何直接或间接后果负责。是否使用、用哪个账号使用，由你自行判断。
