# 构建基线记录（P0 / P1 阶段）

> 本文件记录**实测**结果，不含推测。所有命令、输出、哈希均可复核。
> 生成时间：2026-12-02

---

## 一、环境实况（实测）

| 项 | 值 | 验证方式 |
|---|---|---|
| Visual Studio | Community 2026 **18.10.12210.168** | `vswhere` |
| 安装路径 | `D:\Microsoft Visual Studio\18\Community` | `vswhere` |
| MSVC 工具集 | **14.51.36231** | 目录存在 |
| 编译器版本 | **19.51.36257 x64** | `cl` 版本输出 |
| PlatformToolset | **v145**（已注册） | `MSBuild\Microsoft\VC\v180\Platforms\x64\PlatformToolsets\v145` |
| Windows SDK | 10.0.26100.0 | `D:\Windows Kits\10\Include` |
| MSBuild | 18.10.1.42706（x86 与 amd64 均在） | 路径存在 |

**结论：C++ 工具链齐全，可以编译。**

> 此前"工作负载未装"的判断有误 —— 当时用 `Get-ChildItem -Filter` 在 ConstrainedLanguage 模式下漏报。实际 `cl.exe` 存在（893288 字节）。

---

## 二、P0：R3nzSkin.dll 编译成功（实测）

### 命令

```powershell
$v = "D:\Microsoft Visual Studio\18\Community"
& "$v\MSBuild\Current\Bin\MSBuild.exe" `
    /nologo /p:Platform=x64 /p:Configuration=ChinaServer /m /v:m `
    /p:OutDir=C:\Users\wang\Desktop\R3nzSkin\artifacts\p0-baseline\ `
    C:\Users\wang\Desktop\R3nzSkin\repo\R3nzSkin\R3nzSkin.vcxproj
```

### 结果

```
R3nzSkin.vcxproj -> ...\artifacts\p0-baseline\R3nzSkin.dll
```

| 项 | 值 |
|---|---|
| 文件大小 | **481,792 字节** |
| SHA-256 | `D1F838271F544A8F6FAB415AF7A9918B6F7F25E2DDAA9E3F036FEA7424BC7AFC` |
| 架构 | **x64 (0x8664)** ✓ |
| 类型 | **DLL** ✓ |
| ImageBase | 0x180000000 |
| SizeOfImage | 0x7B000 |
| 节区数 | 6（`.text` `.rdata` `.data` `.pdata` 等，正常 PE） |

### 警告（不阻塞，但需记录）

均为 `GUI.cpp` 中的 C4267 / C4018 / C4244 —— 有符号/无符号与 `size_t→int` 转换。
**P2 阶段应逐条确认**，不得一律关闭（见开发执行方案的"不要用关闭警告掩盖问题"）。

### 这证明了什么

- v145 工具集**可以**编译本项目，`PlatformToolset` 改动有效
- 上游代码在 VS2026 + MSVC 14.51 下**无编译错误**
- 产出的确实是 x64 DLL，不是 x86

### 这没有证明什么

- **未证明能在国服运行**（特征码全为占位）
- **未做任何内存实测**

---

## 三、P1：sigcheck 双实现差分（实测，240/240 通过）

### 过程中修复的 4 个真实缺陷

| # | 缺陷 | 现象 | 修复 |
|---|---|---|---|
| 1 | 源文件 UTF-8 无 BOM，MSVC 按 GBK 解析 | 大量 `C2039`/`C2001 字符串字面量中的换行符` | 编译加 `/utf-8` |
| 2 | selftest 里 `const std::int32_t rel = 0;` 又被 `memcpy` 写 | `C2664 无法将参数 1 从 const int32_t* 转换为 void*` | 去掉 `const` |
| 3 | C++ 版判定逻辑未与 Python 版同步（1 处命中就判"可用"，且恒 `return 0`） | 目标一致但退出码不同 | 判定改为以"解引用成功"为前提 |
| 4 | 相对位移用 `uint64` 运算，负偏移变成巨大正数；Python 打印出 `0x-76B...` 非法表示 | target 个数与值不一致 | 改**带符号** `int64` 运算，负偏移显式标记 |

> 缺陷 3 是"假 PASS"的**第二次**出现 —— 说明该类错误极易复发，必须靠差分测试拦截。

### 最终结果

```
对比组合数: 240
一致 (SAME): 240
不一致 (MISMATCH): 0

结果: PASS
```

- 语料：`kernel32.dll` / `user32.dll` / `ntdll.dll` / `d3d11.dll` / `dxgi.dll`（5 个真实 PE）
- 码集：12 条（长码/短码/含通配/无通配/栈帧/E8 前缀/ret）
- 语义：`none` / `read` / `relative` / `call` 共 4 种
- 输出：`artifacts/p1-tools/diff-report.json`（含全部 240 条明细）

### 各自 selftest

| 实现 | 通过项 | 退出码 |
|---|---|---|
| `sigcheck.exe`（MSVC 编译） | 7 项全 OK | 0 |
| `sigcheck.py`（Python） | 8 项全 OK | 0 |

> C++ 版比 Python 版少 1 项是因为最后一项（`换用 --read 语义后成功解出`）在 C++ 版未单独实现，
> 但该行为已由 240 组差分覆盖（`read-mov` + `--read` 组合）。**不影响结论**。

---

## 四、注入器构建：**受阻（未解决）**

### 症状

```
error MSB3821: 无法处理文件 R3nzUI.resx，因为它位于 Internet 或受限区域中，
               或者文件上带有 Web 标记。
```

### 已尝试且无效

| 尝试 | 结果 |
|---|---|
| `Unblock-File` | 无效（文件无 `Zone.Identifier` 流，已验证只有 `:$DATA`） |
| 复制到短路径 `...\b\inj\` | 无效（路径不是原因） |
| `MSBUILDDISABLEZONECHECK=1` | 无效 |
| `/p:GenerateResourceNeverLockTypeAssemblies=true` | 无效 |
| 改用 `amd64\MSBuild.exe` | **部分有效** —— 越过了 `MSB4216`（任务宿主），但仍卡 `MSB3821` |

### 判断

这是 `GenerateResource` 任务对 `.resx` 的 IE 区域判定，与 C++/CLI 组件无关（编译器本身已成功编译了 `Injector.cpp` 和 `main.cpp`，**只在资源生成阶段失败**）。

### 影响与备选

**不影响 P0 的 DLL 产出**。注入器是独立工程，可延后。

三条备选路径（按推荐顺序）：

1. **移除 .resx 依赖**：`R3nzSkin_Injector.vcxproj` 引用了 `R3nzUI.resx` 作为 WinForms 资源。该文件只含窗体布局字符串。可改为**纯代码创建窗体**（不加载 .resx），彻底避开 `GenerateResource` 任务。
2. **手工运行 resgen**：先单独 `resgen R3nzUI.resx` 生成 `.resources`，再让项目引用 `.resources` 而非 `.resx`。
3. **换 MSBuild 版本**：用 VS2022 自带的 MSBuild（若可另装）处理该工程。

> **不虚构可行性**：以上 3 条均未实测。选定后需实测确认。

---

## 五、当前可交付物

| 文件 | 状态 |
|---|---|
| `artifacts/p0-baseline/R3nzSkin.dll` | ✅ 已产出，x64，481792 字节 |
| `artifacts/p1-tools/sigcheck.exe` | ✅ 已编译，7 项 selftest 通过 |
| `artifacts/p1-tools/diff-report.json` | ✅ 240 组差分明细，0 不一致 |
| `artifacts/p1-tools/corpus/*.dll` | ✅ 5 个真实 PE 语料 |
| `R3nzSkin_Injector.exe` | ❌ 受阻于 MSB3821 |

---

## 六、阶段状态更新

| 阶段 | 原状态 | 现状态 |
|---|---|---|
| **P0** 工具链 + 基线 | 阻塞（以为无编译器） | ✅ **DLL 已编译** |
| **P1** 工具置信化 | 未验证 | ✅ **240/240 差分通过** |
| P2 结构改造 | 未开始 | 可开始 |
| P3 注入器 | 未开始 | 部分受阻（见第四节） |
| P4 特征码 | 阻塞 Q1 | 仍阻塞 |
| P5 端到端 | 阻塞 | 仍阻塞 |
