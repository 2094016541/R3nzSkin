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

**风险自负**：本项目通过让游戏加载一个非官方 `hid.dll` 来实现换肤。
这在腾讯 ACE 的检测范围内，**无法保证不被封号**。
建议只用小号测试，并且在你能够承受损失的账号与机器上使用。

---

## 这个项目是什么

交付物只有**一个文件**：`hid.dll`。
它是一个**代理 DLL**，同时扮演两个角色：

| 角色 | 作用 |
|---|---|
| 代理 `hid.dll` | 转发系统 `hid.dll` 的全部 45 个导出，游戏输入不受影响 |
| 换肤载荷 | 在游戏进程内挂钩 `IDXGISwapChain::Present`，绘制菜单并改写皮肤字段 |

游戏自身会从 `Game\` 目录加载 `hid.dll`，本项目利用这一点把载荷带进进程。
**不需要注入器，不需要启动器，不需要改注册表。**

## 能做什么

- 在自己屏幕上显示客户端已拥有但你没有的皮肤
- 支持英雄、小兵、防御塔、饰品、野怪

## 做不到

- 让其他玩家看到你的皮肤（只改本机显示）
- 解锁或拥有皮肤（服务端不受影响）

---

## 一、下载即用（推荐）

不想编译就从 [Releases](https://github.com/2094016541/R3nzSkin/releases) 下载：

1. 下载最新 release 里的 `R3nzSkin-CN-<版本>.zip`
2. 解压
3. **关闭游戏**（含客户端），把 `hid.dll` 复制到游戏的 `Game` 目录
   默认类似 `D:\Game\weGameApps\英雄联盟\Game\`
   （判断对不对：那个目录里应该有 `League of Legends.exe`）
4. 启动游戏，进对局，按 `Insert` 打开菜单

卸载：删掉游戏 `Game` 目录下的 `hid.dll`。
若删完游戏起不来，用游戏客户端自带的「修复」功能恢复。

压缩包内：

| 文件 | 说明 |
|---|---|
| `hid.dll` | 产物 |
| `README-使用方法.md` | 完整说明 |
| `安装说明.txt` | 最短步骤 |
| `LICENSE` | MIT |

校验（可选）：

```powershell
certutil -hashfile "R3nzSkin-CN-v1.0.0.zip" SHA256
```

与 release 附带的 `SHA256SUMS.txt` 对照。该文件在 zip **外面**，
含两行：`hid.dll`（装完后核对）与 zip 本身（解压前核对）。

> **哈希不能跨版本比对** —— 构建时间被编进二进制，每次构建结果都不同。
> 只能用同一份 release 里的 `SHA256SUMS.txt` 来比对。

---

## 二、使用

1. 启动游戏，进训练模式或普通对局
2. 按 `Insert` 呼出菜单
3. 在「全局皮肤」页选择皮肤
4. `PageUp` / `PageDown` 切换
5. 再按 `Insert` 关闭菜单

| 按键 | 作用 |
|---|---|
| `Insert` | 开/关菜单 |
| `PageUp` | **上一个**皮肤（默认开启） |
| `PageDown` | **下一个**皮肤（默认开启） |
| `Ctrl+5` | 切换形态（仅部分英雄：卡特/雷克顿/赏金/拉克丝/娑娜等） |

小兵 / 防御塔 / 野怪换肤需要**对局内已刷出对应单位**才能观察；
第一波小兵约在对局开始后 **1 分 30 秒**出现。

---

## 三、从源码构建

### 前置

| 项 | 要求 |
|---|---|
| 系统 | Windows x64 |
| Visual Studio | 2026，含「使用 C++ 的桌面开发」（工具集 v145） |

构建脚本用 `vswhere` 自动定位 VS，**不要求 VS 在 PATH 里**，
也**不需要** `.sln` / `.vcxproj`。

### 构建

```powershell
cd C:\Users\wang\Desktop\R3nzSkin

# 推荐：先清中间产物再全量构建
cmd /c "tools\proxy\build_proxy_full.bat clean"
cmd /c "tools\proxy\build_proxy_full.bat > artifacts\_build.txt 2>&1"
Get-Content artifacts\_build.txt -Tail 5
```

成功输出：

```
BUILD OK -> ...\artifacts\proxy\hid.dll
  hid.dll  1740800 bytes
```

| 命令 | 作用 | 输出位置 |
|---|---|---|
| `tools\proxy\build_proxy_full.bat` | 增量构建 | `artifacts\proxy\hid.dll` |
| `tools\proxy\build_proxy_full.bat clean` | 清中间产物与产物 | — |
| `tools\proxy\build_proxy.bat` | **仅探针**，无换肤载荷 | `artifacts\_probe\hid.dll` |
| `tools\proxy\build_loadtest.bat` | 构建加载测试程序 | `artifacts\_tools\loadtest_full.exe` |

**所有产物与中间文件都落在 `artifacts\` 内**，仓库根目录不会产生垃圾：

```
artifacts\
  proxy\hid.dll             ← 最终产物
  _probe\obj_full\          ← 中间 .obj 与暂存 DLL
  _tools\loadtest_full.exe  ← 加载测试程序
  release\                  ← 打包输出（打包时才有）
```

> **为什么 `clean` 不是可选项**：链接用 `"%OBJ%\*.obj"` 通配符。
> 某源文件改名/删除后，其陈旧 `.obj` 仍会被链进 DLL ——
> **构建成功，但产物行为像旧版本**。这是静默失败，排查成本极高。

### 部署

```powershell
# 自动探测游戏目录 + 安装（需管理员）
tools\proxy\deploy_proxy.cmd --deploy

# 或手动复制（路径含中文，务必加引号）
Copy-Item artifacts\proxy\hid.dll "D:\Game\weGameApps\英雄联盟\Game\hid.dll" -Force
```

安装后核对哈希：

```powershell
(Get-FileHash artifacts\proxy\hid.dll -Algorithm SHA256).Hash
(Get-FileHash "D:\Game\weGameApps\英雄联盟\Game\hid.dll" -Algorithm SHA256).Hash
```

> **部署副本会消失。** 曾观测到 `Game\hid.dll` 莫名不存在。
> 每次进游戏前先确认它还在、且哈希一致。

---

## 四、验证

### 4.1 静态验证（不需要游戏）

```powershell
cmd /c "tools\proxy\build_loadtest.bat"
cmd /c "artifacts\_tools\loadtest_full.exe > artifacts\_lt.txt 2>&1"
Get-Content artifacts\_lt.txt -Tail 12
```

期望：

```
pass=5 fail=0
VERDICT: PASS - merged DLL loads and forwards correctly.
```

这 5 项证明：DLL 能被加载、45 个转发导出完整、`HidD_GetHidGuid` 与系统
DLL 逐字节一致、非法句柄行为等价、载荷线程不会拖死宿主。

> **加载测试通过 ≠ 游戏里能用。** 它只证明 DLL 不会破坏输入转发。

### 4.2 真机验证

```powershell
# 重置日志基线（关键：否则旧对局日志会污染判读）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\log_mark.ps1

# 启动游戏，进对局，等第一波小兵（约 1 分 30 秒）
# 按 Insert 选皮肤，试 PageUp / PageDown
# 玩满 3 分钟再退出，然后：
powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\report_logs.ps1 -Key
```

### 4.3 日志在哪

DLL 按顺序尝试三个位置，实际只写第一个能用的：

| 顺序 | 路径 |
|---|---|
| 1 | `%TEMP%\r3nz_dll.log` |
| 2 | `%LOCALAPPDATA%\Temp\r3nz_dll.log` |
| 3 | `<DLL 所在目录>\r3nz_dll.log` |

> 若游戏从被改过 `TEMP` 的终端拉起，日志会落进那个子目录。
> 按老路径找不到时，去 `%LOCALAPPDATA%\Temp` 找。

### 4.4 关键日志行

| 行 | 期望 | 含义 |
|---|---|---|
| `dxgi_present::hooked FIRST CALL` | True | **挂钩真的生效**（`self_hook SUCCEEDED` 不算） |
| `render: FIRST DRAW executed` | True | 菜单画出来了（**不等于换肤生效**） |
| `render: calling init()` | True | 进入下发流程 |
| `list probe: BEGIN ... (async tid=)` | 有 | 列表扫描在独立线程（否则会卡顿） |
| `minion list OK sample=Minion_*` | True | 装到了真小兵列表 |
| `minion list looks wrong` | **False** | 装错了列表 |
| `isLaneMinion SEH caught` | **False** | 虚表槽 `0xEB` 调用异常 |
| `goldRedirect SEH caught` | **False** | `owner` 函数指针调用异常 |
| `set_skin read-back MISMATCH` | **False** | skin 偏移写错位置（严重） |

---

## 五、发布新版本（维护者）

完整流程见 [`tools/release/RELEASE-HOWTO.md`](tools/release/RELEASE-HOWTO.md)。
最短路径：

```powershell
cmd /c "tools\proxy\build_proxy_full.bat clean"
cmd /c "tools\proxy\build_proxy_full.bat"
cmd /c "artifacts\_tools\loadtest_full.exe"          # 必须 5/5 PASS

# 编辑 VERSION 写新 tag，然后：
cmd /c "tools\release\package_release.bat"

git add -A && git commit -m "release: v1.0.0"
git tag v1.0.0 && git push origin main --tags
# 然后到 GitHub Releases 上传 zip 与 SHA256SUMS.txt
```

打包产物在 `artifacts\release\`：

| 文件 | 用途 |
|---|---|
| `R3nzSkin-CN-<tag>.zip` | 上传到 release |
| `SHA256SUMS.txt` | 一并上传 |

---

## 六、二次开发

完整维护手册（模块职责、调用链、偏移解析、探针机制、扩展点、禁止事项）
在 `docs\26-维护手册-构建部署验证与二次开发.md`。

> **注意**：`docs\` 与 `.dsh\` 都被 `.gitignore` 排除，**不在版本库里**。
> 这些文档只存在于开发机上，克隆仓库后并不存在。
> 因此下文提到 `docs\xx-*.md` 的地方都是**本地文件引用**，不是可点击的仓库链接。

要快速了解代码结构，先看这几处：

| 想看 | 去哪 |
|---|---|
| 进程内启动链 | `R3nzSkin.cpp` 的 `DllAttach` + `tools\proxy\hid_proxy.cpp` 的 `payload_thread` |
| 每帧干什么 | `Hooks.cpp` 的 `Hooks::render()` |
| 偏移表 | `R3nzSkin\offsets.hpp`（初值全 0，运行时由探针填写） |
| 游戏对象布局 | `R3nzSkin\SDK\*.hpp` |

### 三条硬性禁止

1. **禁止臆造国服特征码。** `memory.hpp` 里的 `[SIG_*_CN]` 占位就是这个意思：
   未取证的码留空，让可选路径降级。取证方法见 `docs\17-参考工具逆向-国服特征码表.md`。
2. **不要用地址大小判断指针有效性。** `player > base` 在本客户端**恒假**
   （真机 `player=0x94E02010` < `base=0x140000000`），曾导致整条功能链静默跳过。
   用 `is_readable_pointer()`（`VirtualQuery`）。
3. **不要在渲染线程做重活。** 列表扫描曾同步跑 3.7 秒，
   正是玩家一进对局画面冻住的原因。现在必须异步。

### 改脚本时的编码要求

| 文件 | 要求 | 自检 |
|---|---|---|
| `*.bat` | **纯 ASCII + CRLF** | `python tools\release\normalize_bat.py "tools\release\*.bat"` |
| `*.ps1`（含中文） | **UTF-8 with BOM** | `python tools\release\ensure_ps1_bom.py "tools\release\*.ps1"` |

`cmd.exe` 按 OEM 码页逐字节解析批处理，UTF-8 中文串里的字节可能被读成引号，
导致后半行被当成命令执行。`.ps1` 无 BOM 时 Windows PowerShell 5.1 按 GBK 读，
中文路径会乱码。两者都实际踩过。

---

## 目录结构

```
R3nzSkin\                 换肤载荷源码
  Hooks.cpp               Present 挂钩、render() 主循环、init() 下发、SEH 兜底
  memory.cpp              Search() 特征码扫描、探针实现
  stack_probe.cpp         CharacterDataStack 偏移的结构自洽校验
  list_probe.cpp          英雄/小兵/塔列表的进程内定位（异步）
  GUI.cpp                 菜单与页脚
  SDK\                    游戏对象布局与访问器
  offsets.hpp             运行时偏移表
tools\
  proxy\                  ★ 当前构建链（hid_proxy.cpp / build_proxy_full.bat）
  release\                ★ 发布打包（package_release.bat / RELEASE-HOWTO.md）
  datamine\               皮肤表与炫彩数据采集
  diagnostics\            日志判读与离线复现脚本
  sigcheck\               特征码取证
  probe\ dump_module\ pe_probe\   历史排查工具（非构建链）
artifacts\                构建产物（.gitignore 排除）
  proxy\hid.dll           ★ 最终产物
  release\                发布包
docs\                     文档集（.gitignore 排除，仅存于开发机）
VERSION                   当前发布版本号
```

---

## 常见问题

| 现象 | 先查 |
|---|---|
| 进游戏无菜单 | 日志有无 `FIRST CALL`；`hid.dll` 是否还在、哈希是否与 release 一致 |
| 菜单出来但皮肤不变 | `render: calling init()`、是否选了默认皮肤 |
| 进对局卡住几秒 | `list probe: BEGIN` 的 tid 是否等于 Present 的 tid |
| 小兵不换肤 | `minion list OK` / `minion list looks wrong` |
| 游戏闪退 | `SEH caught` 系列、`SIG_GOLDREDIRECT` |
| 日志找不到 | 三个候选路径（见 4.3） |
| 构建"成功"但行为像旧版 | 是否跑过 `clean` |
| 解压后没有 `hid.dll` | 杀软删了，去隔离区恢复并加白名单 |

---

## 许可证

[MIT](LICENSE) —— 与上游 R3nzSkin 一致。

原始版权归 R3nzTheCodeGOD 与 B3akers 所有，本仓库的国服适配部分在此基础上修改。

---

## 免责声明

本项目仅供技术学习与研究。使用本项目可能违反游戏用户协议，并可能导致账号被封禁。
作者不对任何直接或间接后果负责。是否使用、用哪个账号使用，由你自行判断。
