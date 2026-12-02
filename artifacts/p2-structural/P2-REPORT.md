# P2 结构改造记录（实测）

> 本文件只记录**实际编译并验证过**的结果。未做实测的项目明确标注。

---

## 一、已完成的改造（8 项）

| 编号 | 文件 | 改动 | 编译验证 |
|---|---|---|---|
| **A1** | `memory.hpp` | 每条 `offset_signature` 的 `pattern` 预置国服槽位注释 `// [SIG_*_CN] 待补充（Q1/Q2）`，保持 `vector<string>` 多码能力 | ✅ |
| **A3** | `memory.cpp` | 新增 `find_signature_all()`：逐节遍历（跳过非代码节）、长度取 `max(SizeOfRawData, VirtualSize)`、命中上限 64；`find_signature()` 改为取其首项 | ✅ |
| **A4** | `memory.cpp` | 删除全部 `MessageBoxA`；`RETRY_MAX = 8` 上限重试；整组失败只置状态不提示；`catch(...)` 兜底 | ✅ |
| **A5** | `memory.hpp` / `memory.cpp` | `offset_signature` 增加 `optional` / `attempted` / `resolved`；`Memory` 增加 `searchComplete` / `missingRequired` / `missingOptional`；逐条独立降级 | ✅ |
| **C1** | `Hooks.cpp::install` | `swapChain` 为空时不再 `MessageBoxA + ExitProcess`，改为记日志并跳过 UI | ✅ |
| **C3** | `Hooks.cpp::init_imgui` | 三个字体逐个判返回值；全失败则 `AddFontDefault()` 兜底；字体目录不可用时同样兜底 | ✅ |
| **C8** | `GUI.cpp` | 移除 "Change Nick"（`get_name()` + `AString__Assign` 调用链的入口） | ✅ |
| **M4** | `Hooks.hpp` / `Hooks.cpp` / `SDK/AIBaseCommon.cpp` | 每帧下发改为"对象数变化或 `consumeForceApply()`"；`change_skin` 增加幂等短路 | ✅ |

---

## 二、编译结果

```
R3nzSkin.vcxproj -> ...\artifacts\p2-structural\R3nzSkin.dll
```

| 项 | P0 基线 | P2 改造后 |
|---|---|---|
| 大小 | 481,792 | **481,280** |
| SHA-256 | `D1F83827...4BC7AFC` | `41BA43EE5382C6D7166FD17B8D7AA2DAA285B0E2A35EDD2722FFA50B039CED6F` |
| 架构 | x64 | x64 |

体积减少 512 字节，符合"删除 MessageBox 调用 + 简化每帧逻辑"的预期。

---

## 三、验证证据

### 3.1 A4 生效：`MessageBoxA` 已从导入表消失

```
[USER32.dll] (22 项)   ← 不再包含 MessageBoxA
[KERNEL32.dll] (37 项)
  ExitProcess          ← 保留，属于 R3nzSkin.cpp 正常退出路径
```

判据：编译产物不再依赖 `MessageBoxA`。这条直接证明了"全屏下弹框不可见导致静默卡死"的根因被移除。

### 3.2 过程中修复的编译问题

| 问题 | 现象 | 修复 |
|---|---|---|
| **源文件含 UTF-8 中文注释，MSVC 按 GBK 解析** | `Hooks.hpp(19): error C2059: 语法错误:"{"`，并连锁导致 `d3d11.h`/`dxgi.h` 大量报错 | 给两个项目的 `ClCompile` 增加 `<AdditionalOptions>/utf-8</AdditionalOptions>` |
| `ChinaServer|x64` 配置原本没有 `AdditionalOptions` 行 | 只加在 `RiotGamesServers|x64` 不生效 | 直接在 `ChinaServer|x64` 的 `ClCompile` 内补加 |

> 这个坑值得记录：**只要源文件里有中文注释，本项目就必须带 `/utf-8`**。否则报错会出现在 `d3d11.h` 这类系统头里，把排查引向完全错误的方向。

---

## 四、尚未验证的部分（明确标注）

| 项 | 状态 | 原因 |
|---|---|---|
| **F1 单码失效不弹框** | ⚠️ **未实测** | 需要注入到运行中的游戏才能观察。当前无 Q1，注入器也未构建成功 |
| **F2 全码失效只提示一次** | ⚠️ **未实测** | 同上 |
| **F3 部分可用继续执行** | ⚠️ **未实测** | 同上 |
| **F4 A3 扫描范围（新旧对比）** | ⚠️ **未实测** | 需要构造 `VirtualSize > SizeOfRawData` 的测试 PE 并在进程中扫描 |
| **F5 C1 降级不杀进程** | ⚠️ **未实测** | 需注入并强制 `swapChain = nullptr` |
| **M4 写入降频效果** | ⚠️ **未实测** | 需运行时观测写入次数 |

**只有"能编译"和"导入表变化"这两项是实测的。**
故障注入的 5 组实验全部需要运行时环境，必须等注入器可用 + Q1 到位。

> 这正是开发执行方案里 L3 的要求：不能以"编译通过"代替"行为正确"。

---

## 五、下一步

P2 的代码改造已完成并可编译。要完成 P2 的**验证**部分，需要：

1. 解决注入器 `MSB3821` 阻塞（见 `BUILDINFO.md` 第四节）
2. 拿到 Q1 的 dump
3. 在训练模式中注入，观察日志

在此之前，P2 只能标记为"改造完成、验证待做"，不能标记为"完成"。
