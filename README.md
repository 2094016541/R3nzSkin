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
只在你能够承受永久失去的账号与机器上使用。

这不是"防封工具"，也没有任何"过检测"或"隐身"能力。在官方规则下，**"具有换肤功能"本身即违规**，
不看功能有没有打开、不看皮肤你有没有买。完整说明（官方原文、处罚公示、为什么"换小号"不算隔离）
见 **[风险与限制](#风险与限制)** —— 请先读完再用。

---

## 这个项目是什么

产品本体只有**一个文件**：`hid.dll`。
它是一个**代理 DLL**，同时扮演两个角色：

| 角色 | 作用 |
|---|---|
| 代理 `hid.dll` | 转发系统 `hid.dll` 的全部 45 个导出，游戏输入不受影响 |
| 换肤载荷 | 在游戏进程内挂钩 `IDXGISwapChain::Present`，绘制菜单并改写皮肤字段 |

游戏自身会从 `Game\` 目录加载 `hid.dll`，本项目利用这一点把载荷带进进程。
**不需要注入器，不需要启动器，不需要改注册表。**

---

## 一、下载即用（推荐）

不想编译就从 [Releases](https://github.com/2094016541/R3nzSkin/releases) 下载：

1. 下载最新 release 里的 `*.zip`
2. 解压
3. **关闭游戏**（含客户端），把 `hid.dll` 复制到游戏的 `Game` 目录
   默认类似 `D:\Game\weGameApps\英雄联盟\Game\`
   （判断对不对：那个目录里应该有 `League of Legends.exe`）
4. **建议顺手做一次**：右键 `R3nzSkin注入程序.exe` → 以管理员身份运行（打开图形界面；会自动识别游戏目录并显示 `hid.dll` 版本，版本号读自 `hid.dll` 文件本身：`1.3.5.0` 显示为 `1.3.5`）。
   客户端会在**启动游戏时**把 `Game\hid.dll` 当多余文件删掉（issue #1），
   点界面上的「安装」后，后台守护会在游戏运行期间把被删的文件约 0.25 秒内自动补回（默认不写登录自启）。**不需要装 Python。**
   以后 `hid.dll` 更新时只需把新 `hid.dll` 放进游戏目录，注入程序无需重新下载。
5. 启动游戏，进对局，按 `Insert` 打开菜单

卸载：在界面点「卸载」（停止守护、清理安装目录，并删除游戏目录中由本程序放入的 `hid.dll`；官方/其他 `hid.dll` 不会动）。
若删完游戏起不来，用游戏客户端自带的「修复」功能恢复。

压缩包内：

| 文件 | 说明 |
|---|---|
| `hid.dll` | 产物 |
| `R3nzSkin注入程序.exe` | 单文件图形界面（源码/构建产物内部名 `keepalive.exe`）：自动识别游戏目录、显示 `hid.dll` 版本、安装 / 刷新状态 / 卸载（不需要 Python、PowerShell 脚本）；兼容命令行 `-Install / -Watch / -Status / -Uninstall` |
| `README-使用方法.md` | 完整说明 |
| `安装说明.txt` | 最短步骤 |
| `LICENSE` | MIT |

---

## 二、使用

1. 启动游戏
2. 按 `Insert` 呼出菜单
3. 在「全局皮肤」页选择皮肤（**按英雄自动记住**，下次进入同一英雄会自动恢复上次选择）
4. `PageUp` / `PageDown` 切换
5. 再按 `Insert` 关闭菜单

| 按键 | 作用 |
|---|---|
| `Insert` | 开/关菜单 |
| `PageUp` | **上一个**皮肤（默认开启） |
| `PageDown` | **下一个**皮肤（默认开启） |
| `Ctrl+5` | 切换形态（仅部分英雄：卡特/雷克顿/赏金/拉克丝/娑娜等） |

> **当前只支持英雄换肤**（含炫彩、特效、音效、配音）。
> 小兵 / 防御塔 / 野怪 / 饰品换肤**已移除**——真机实测不生效，
> 保留界面只会让人以为"选了没反应"是 bug。详见 `docs\30`。

---

## 三、从源码构建

喜欢折腾的可以试一下

### 前置

| 项 | 要求 |
|---|---|
| 系统 | Windows x64 |
| Visual Studio | 2026，含「使用 C++ 的桌面开发」（工具集 v145） |

### 构建

```powershell
cd R3nzSkin

# 一键：clean -> build -> 校验 -> 打包，最后打印摘要
cmd /c "tools\release\oneclick_release.bat"

# 只要构建产物、不打包
cmd /c "tools\release\oneclick_release.bat build"

# 或手动分步：先清中间产物再全量构建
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

---

## 四、验证

### 4.1 静态验证（不需要游戏）

```powershell
cmd /c "tools\proxy\build_loadtest.bat"
cmd /c "artifacts\_tools\loadtest_full.exe > artifacts\_lt.txt 2>&1"
Get-Content artifacts\_lt.txt -Tail 12

# 输出
pass=5 fail=0
VERDICT: PASS - merged DLL loads and forwards correctly.
```

### 4.2 真机验证

```powershell
# 重置日志基线（关键：否则旧对局日志会污染判读）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\log_mark.ps1

# 启动游戏，进对局，按 Insert 选一个英雄皮肤，试 PageUp / PageDown
# 玩满 3 分钟再退出，然后：
powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\report_logs.ps1 -Key
```

### 4.3 日志在哪

**诊断日志默认关闭**：正常运行不写任何日志文件。要排查时，先在**启动游戏的那个环境**里显式设置 `R3NZSKIN_DIAG_LOG=1`（只接受精确值 `1`）：

```powershell
$env:R3NZSKIN_DIAG_LOG = "1"
# 从同一个终端启动游戏；验证完关闭终端或 Remove-Item Env:R3NZSKIN_DIAG_LOG
```

开启后，每个文件只写**一个**位置（`%TEMP%` 指游戏进程的 `GetTempPathW()`）；写入失败即放弃，不回退到 `%LOCALAPPDATA%\Temp`，也不会写进 `hid.dll` 所在目录：

| 文件 | 来源 | 默认 |
|---|---|---|
| `%TEMP%\r3nz_dll.log` | `R3nzSkin/heartbeat.hpp` 心跳/功能日志 | 静默 |
| `%TEMP%\r3nz_sig.log` | `R3nzSkin/memory.cpp` 特征码扫描报告 | 静默 |
| `%TEMP%\r3nz_proxy_attach_<pid>.log` | `tools/proxy/hid_proxy.cpp` 代理心跳 | 静默 |

> 磁盘上若留有旧版本写下的 `r3nz_*.log`，它们只是历史文件，不会开启日志开关。
> 若游戏从被改过 `TEMP` 的终端拉起，开启后日志会落在那个子目录——这是唯一落点。

### 4.4 关键日志行

| 行 | 期望 | 含义 |
|---|---|---|
| `dxgi_present::hooked FIRST CALL` | True | **挂钩真的生效**（`self_hook SUCCEEDED` 不算） |
| `render: FIRST DRAW executed` | True | 菜单画出来了（**不等于换肤生效**） |
| `render: calling init()` | True | 进入下发流程 |
| `list probe: BEGIN ... (async tid=)` | 有 | 列表扫描在独立线程（否则会卡顿） |
| `change_skin: dispatch ... layoutOk=1` | 有 | 英雄皮肤下发成功 |
| `set_skin read-back MISMATCH` | **False** | skin 偏移写错位置（严重） |
| `change_skin SKIPPED: stack offset unusable` | **False** | 偏移未测出，换肤不会执行 |
| `GUI menu build SEH caught` | **False** | 菜单构建异常 |

---

## 风险与限制

这一节不是"注意事项"，而是**结论边界**。不读完就使用，容易把"换了个皮肤"误当成"账号安全了"。

### 1. 官方规则下，"有换肤功能"本身就违规

《关于打击"换肤"非法外挂的公告》（英雄联盟运营团队，2015-02-03）原文：

> "开启具备更替游戏内皮肤功能的插件，或未经官方授权直接替换客户端资源以实现皮肤的使用……
> 均将被认为使用了非法外挂，属于违规行为，此类行为将导致《英雄联盟》帐号被封禁。"

> "任何插件只要具有'换肤'功能，**即使未打开或激活该功能**，均会被认定为非法外挂。"

> "**即使你已拥有该皮肤**，打开插件或替换客户端资源依然会被惩罚。"

这三句分别否掉了三种常见的自我安慰：**"我没开菜单"**、**"皮肤我买了"**、**"我只改本地"**。
只要 `hid.dll` 在游戏里加载、换肤功能存在，就已经落在处罚规则覆盖范围内 —— 与菜单开没开、
选了哪个皮肤无关。

### 2. 处罚是成批执行且可能延迟的，不是"当场发现"

腾讯游戏安全中心公开的处罚公示中，直接点名"使用换肤插件"，单批人数为 **63870 名**与
**4053 名**，最高封号 **3 年**。

这意味着两件事：**没被立刻封≠安全**（可能在下个批次里），以及**别人没被封≠你不会被封**
（批次判定口径未公开）。

### 3. 本项目不提供任何封号率，也不承诺不被封

本项目只处理本机的配置读写与界面呈现。它**不涉及**服务端数据校验、行为/视觉检测、
截图审核、人工复核等任何非本机层面 —— 这些面本项目没有能力观测，因此**无法给出任何封号概率**，
更**不承诺"不被封"**。

公示数字只作**官方处罚事实**引用，**不得**用来反推概率或某个检测点的权重。
凡看到"防封""过检测""隐身""安全不封"这类说法，都与本项目的结论不符。

### 4. "换小号"不等于隔离

ACE 官方产品页公开介绍设备维度能力：

> "设备封禁：通过多维度数据精准标识一台PC设备，在实际应用中，**可针对小号作弊、惯犯作弊
> 的机器进行封禁打击**。"

也就是说，"换小号"这条最常见的规避思路，正是该能力公开点名的目标场景之一。该能力**是否实际
用于换肤处罚、是否连带同设备其他账号**，属未知，但已足以否定"小号=安全隔离"的确定性。
同理，"借号""共用设备"也不构成隔离。

### 5. 这份文档本身会更新

官方规则若有更新，**以官方原文为准**；本节的引用只反映撰写时可查到的版本。

---

## 常见问题

| 现象 | 先查 |
|---|---|
| **不确定装的是哪一版** | `hid.dll` 右键属性 → 详细信息 → 文件版本；或看菜单底部（应显示 `v1.3.5`） |
| 进游戏无菜单 | 日志有无 `FIRST CALL`；`hid.dll` 是否还在、哈希是否与 release 一致 |
| **玩一段时间后菜单没了 / 文件消失** | `Game\hid.dll` 不在客户端文件清单里，**启动游戏时的预检就会删它**（issue #1），不只是手动「修复」时才删。**不需要 Python**：右键 `artifacts\keepalive\keepalive.exe`（发布包内为 `R3nzSkin注入程序.exe`）以管理员身份运行 → 在图形界面点「安装」，之后游戏运行期间被删会自动补回（默认 250ms 轮询，约 0.25 秒内），源码/构建见 `tools\keepalive\`。机制见 `docs\38`、`docs\48` |
| 菜单出来但皮肤不变 | `render: calling init()`、是否选了默认皮肤 |
| 进对局卡住几秒 | `list probe: BEGIN` 的 tid 是否等于 Present 的 tid |
| 皮肤选了没反应 | 是否选了「默认」；`change_skin: dispatch` 的 `layoutOk` 是否为 1 |
| **选好的皮肤下次进游戏又变回默认** | v1.3.5 起会按英雄记住上次选择（`文档\R3nzSkin\R3nzSkin64` 里的 `<英雄模型名>.current_combo_skin_index`）。日志应出现 `config: restored saved skin for champion  idx=N` |
| **死亡重生后皮肤回默认** | v1.1.0 已修；v1.3.5 起快速恢复：漂移 0.25 秒即自动切回所选皮肤，1.2 秒后还会强制重建一次兜底。日志判据 `reapply: drift healed`（`wait=` 应为 ~250ms）+ `reapply: confirm rebuild` |
| **死亡重生后模型透明** | issue #3；已修：早期下发若撞上游戏重生重建，确认步（`reapply: confirm rebuild`，跳过幂等短路）会在 1.2 秒内把半成品模型重建干净，不会停留 |
| **稻草人（费德提克）换肤无效** | v1.3.4 已修：游戏模型名是 `FiddleSticks`（大写 S）、表里曾写成 DDragon 的 `Fiddlesticks` → 查表/探针白名单都对不上。日志应出现 `stack probe: FOUND … model=FiddleSticks` |
| **变身英雄（豹女/蜘蛛/龙女/纳尔/凯隐）开大后掉皮肤** | issue #5；已修：开大后**即时**切回所选皮肤（形态模型名回表）。期间快捷键与菜单也照常可用 |
| **劫的影子等克隆体是原皮** | issue #8；已修：影子/镜像/分身（与本体同模型、同队）出生后按本体所选皮肤即时跟随。日志判据：`clone scan` / `drift healed clone` |
| **夹子 / 小蜘蛛 / 劫的影子等离体特效不换肤** | issue #5；已修：皮肤来源在加密 `SkinId` 字段，改为进程内结构探针自动定位（日志 `skinid probe: FOUND`）。只对**之后**重新生成/施放的影子、夹子生效，已存在的不会追溯。若日志为 `no unique candidate` 则本客户端探针不适用，保持原行为（无害） |
| **队友/敌人重生后我们给的皮肤丢了** | issue #5 同构缺口；已修：配置过皮肤的其他英雄现在也会持续看护（日志 `reapply: drift healed other …`） |
| **游戏更新后换肤失效** | 看 `stack probe:` 是 `verified known offset 0x3648`（偏移没变）还是 `verified by layout scan`（偏移变了但已自动找回）。两者都属正常；若出现 `scanned_full=1` 才是真问题 |
| 游戏闪退 | `SEH caught` 系列、`SIG_GOLDREDIRECT` |
| 日志找不到 | 三个候选路径（见 4.3） |
| 构建"成功"但行为像旧版 | 是否跑过 `clean` |
| 解压后没有 `hid.dll` | 杀毒软件删了，去隔离区恢复并加白名单 |

---

## 许可证

[MIT](LICENSE) —— 与上游 R3nzSkin 一致。

原始版权归 R3nzTheCodeGOD 与 B3akers 所有，本仓库的国服适配部分在此基础上修改。

---

## 免责声明

本项目仅供技术学习与研究。使用本项目可能违反游戏用户协议，并可能导致账号被封禁。
作者不对任何直接或间接后果负责。是否使用、用哪个账号使用，由你自行判断。

使用前请阅读 [风险与限制](#风险与限制)。其中说明了：在官方规则下"具有换肤功能"本身即构成违规、
处罚可能成批且延迟执行、本项目不提供任何封号概率也**不承诺不被封**、以及为什么"换小号"
不构成有效隔离。凡把本项目描述为"防封/过检测/隐身"的说法，均非本项目立场。
