# 附录 A：VinciSkin 核实报告与借鉴结论

> 参考仓库：<https://github.com/Vinnnnnci/VinciSkin>
> 核实方式：本地克隆 `vinci/`（`git clone --depth 40`）+ GitHub REST API 元数据 + 逐文件读源码与 ADR。
> 核实时间点：2026-12-01。所有判断都标注了文件与行号依据，未标注的即为**未核实到的部分**。

---

## A.1 一句话结论

**VinciSkin 不是"R3nzSkin 的国服分支"，而是一条根本不同的技术路线：它完全不碰游戏进程的内存。**

R3nzSkin 做的是「注入 DLL → 扫描特征码 → 定位对象 → 改写内存里的 `model`/`skin` 字段」。
VinciSkin 做的是「把改好的资源文件放在别处 → 注入一个只做文件重定向的 DLL → 游戏自己按正常流程加载被替换的资源」。

这决定了它的**版本维护成本结构完全不同**：换肤效果不依赖任何偏移量或特征码，所以游戏改版不会让"换肤"失效，只会让"资源格式"失效。

## A.2 "支持国服"——核实为真，且有可验证的实现证据

不是口头声明，代码里有四个独立证据链：

| 证据 | 文件 | 内容 |
|---|---|---|
| ① 国服安装发现 | `crates/vinciskin-cn/src/install/tencent.rs:11` | `SOFTWARE\Tencent\LOL`，依次探测 `InstallPath` / `InstallLocation`，先 `HKCU` 后 `HKLM` |
| ② 路径归一化 | `tencent.rs:79-93` | 拿到的若是 `...\Game` 会向上取父目录；另有 `find_in_wegame_root()` 扫 `WeGameApps/Games` 两层找含 `Game/Data` 的目录 |
| ③ 国服皮肤目录源 | `crates/vinciskin-cn/src/catalog/gtimg.rs:10-18` | `https://game.gtimg.cn/images/lol/act/img/js/heroList/hero_list.js` 与 `.../js/hero/{id}.js`，即腾讯自己 CDN 的英雄/皮肤表 |
| ④ 版本对齐 | `crates/vinciskin-cn/src/catalog/alignment.rs:47-70` | 拿国服两张表的 `major.minor` 与 Data Dragon 比对，不一致直接 `OutOfSync` 拒绝使用，并区分 `SkinsBehindNotComplete` 等 5 种裁决 |

另有 `crates/vinciskin-cn/tests/fixtures/heroes/` 下 **173 个英雄**的真实 CDN 抓取快照（如 `1.js` = 安妮，59961 字节），以及 `crates/vinciskin-core/tests/cn_catalog_live.rs` 的联网 live 测试（默认 `#[ignore]`）。

UI 层也是真的：`src/routes/cn.tsx`、`src/modules/cn/components/CnCatalog.tsx`、`CnHeroPicker.tsx`、`CnSkinGrid.tsx`、`CnSkinPacks.tsx` 成套存在。

## A.3 "目前可用"——分级判断

我把这句话拆成四个可核实的子命题，逐条给结论。

| 子命题 | 结论 | 依据 |
|---|---|---|
| **仍在维护** | ✅ **成立** | 最后提交 `4068ba8` 2026-11-26；2026-09-01 以来 **40 次提交**；最新 tag `v1.23.2`。GitHub API：`pushed_at` 2026-11-26，`archived: false`，`open_issues: 5` |
| **国服链路能跑通** | ✅ **大概率成立，但未见第三方复现** | 作者在 ADR 里记录了国服特有的失败与对策（见 A.4），这些细节只能实测得到，编不出来。但**我无法验证**：本机无国服客户端、无 Rust 工具链、无 Windows 游戏环境 |
| **注入方式适合国服** | ✅ **成立，且理由明确** | ADR-0059 记录国服游戏以 high integrity 运行，低完整性进程挂钩返回 `Win32=5`；自带 ltk patcher DLL 在国服上 `ossl: .rdata section not found` 导致 init 失败。因此换用 cslol legacy DLL |
| **不会封号** | ❌ **不成立，作者本人否认** | `README.md`「国服说明」：*"个人测试跑了一个月，没有出现异常。但不代表没有风险……存在封号风险。测试结果只覆盖我自己的环境，不保证你的账号安全。"* |

**采纳结论：采纳其技术路线与国服适配的具体做法；不采纳其"可用=安全"的任何暗示；其自带闭源 DLL 不采纳。**

关于成熟度的两点必须说清楚：
1. **仓库很新，代码不新。** GitHub `created_at` 是 2026-11-12，但 ADR 最早日期 2026-08-31，版本号已到 1.23.x，且 ADR 里仍残留旧项目名 `ltk-manager-core`。说明这是**迁移上来的既有代码库**，不是 19 天的新项目——这对"成熟度"是加分，但对"可审计性"是减分（历史不在这个仓库里）。
2. **作者自认最新注入链路"未经过大范围验证"。** `docs/releases/1.23.2.md` 已知问题：*"这条注入链路是这一版重写的，还没经过大范围验证。注入后游戏里没变化的话，把日志发出来。"* 且明确 *"注入必须在 League 启动之前开始"*。

## A.4 最值得借鉴的部分（按价值排序）

### 借鉴 1：国服游戏是 high integrity，注入必须同级 【最高价值】

ADR-0059 原文记录：

```
[LoaderDiag] target elevation=yes integrity=high
Failed to hook: ... Win32=5
```

`Win32=5` = `ERROR_ACCESS_DENIED`。**这是 R3nzSkin 国服适配里最容易被忽略、也最容易误判为"特征码错了"的失败模式。**

对 R3nzSkin 的直接意义：`R3nzSkin_Injector/Injector.cpp:78` 用的是 `OpenProcess(PROCESS_ALL_ACCESS, ...)`，在游戏高完整性下会直接失败。**必须让注入器自身以管理员权限运行**——项目其实已经声明了 `UACExecutionLevel=RequireAdministrator`（`R3nzSkin.vcxproj:147`、`Injector.vcxproj`），但注入器自己的 `enableDebugPrivilege()` 只调了 `SeDebugPrivilege`，**不等于提权到高完整性**。这点必须实测确认。

### 借鉴 2：注入宿主的"选线程"逻辑 【高价值，可直接移植】

`crates/vinciskin-injector/src/main.rs` 解决了一个 R3nzSkin 没处理的问题：**勾错线程会导致 DLL 加载了但永远不初始化**。

它的三步判据（`main.rs:166-190`、`263-319`）：
1. 只找 `League of Legends.exe` 的进程（不按窗口标题全桌面搜——这正是它替换掉 `cslol-inj.exe` 的原因）
2. 只取该进程拥有的顶层窗口，并按「是否可见 + 标题含 `league of legends`」打分
3. **对该窗口发 `WM_NULL`，要求 1 秒内应答**（`SMTO_ABORTIFHUNG | SMTO_BLOCK`）。不应答 = 该线程不泵消息 = 钩上去也白搭，跳过继续等

失败重试 5 次并重新取目标（`main.rs:475-493`），而不是首次失败即退出。

作者记录的原始故障形态（ADR-0060）：
- `Timeout out while waiting for init! TID=…; sent=300; failed=0;`
- `OpenThread(THREAD_QUERY_LIMITED_INFORMATION) failed; Win32=87`

对 R3nzSkin 的意义：`Hooks::install()` 之后如果 DLL 没真正初始化，表现是**游戏正常但菜单按不出来**，极难定位。这套判据把"静默失败"变成"可诊断失败"。

### 借鉴 3：用注册表发现国服安装，而不是猜路径 【中价值，低成本】

`tencent.rs` 的做法：读 `SOFTWARE\Tencent\LOL` 的 `InstallPath`/`InstallLocation`，双 hive 双值名探测，空串跳过，末尾是 `Game` 则上跳一级。外加 `find_in_wegame_root()` 兜底。

对 R3nzSkin 的意义：现在注入器靠 `GetCurrentDirectoryW()` 找 `R3nzSkin.dll`（`Injector.cpp:76,95`），用户必须把工具放对地方。改成注册表定位 + 目录自适应，能消掉一大类"注入器找不到 DLL"的支持成本。

### 借鉴 4：国服皮肤数据来自腾讯 CDN + 版本对齐 【中价值，替代 `translateString` 方案】

R3nzSkin 的 `SkinDatabase::load()` 靠游戏内 `translateString("game_character_skin_displayname_<champ>_<id>")` 翻不到的 id 即视为无效（`SkinDatabase.cpp:24-28`）。这条路**完全绑定 `translateString` 特征码**——它一变，整个皮肤列表就空。

VinciSkin 换成外部数据源：腾讯 CDN 的 `hero_list.js` + 每英雄 `{id}.js`，并带 `alignment.rs` 的版本裁决防止用过期表。

对 R3nzSkin 的意义：可以作为**降级数据源**——`translateString` 找不到时回落到 CDN 表，避免"特征码对但皮肤列表空"这类双重故障。注意 `gtimg.rs` 里的实测细节（`chromaImg` 的 `/1/` 段 404，要从 `instanceId` 重建 URL）是别人踩过的坑，直接可用。

### 借鉴 5：ADR 制度与"推翻自己"的记录方式 【方法论价值】

`docs/adr/` 下 60 篇 ADR，其中 **0056 / 0057 / 0058 三篇状态都是 `Superseded (2026-10-09) by the injection route`**，且正文第一段就写明被谁取代、为什么。

这一点很重要：**如果你只看 `static_swap` 模块的代码（它还在），会以为"写游戏自己的档案"是当前方案，其实早就被推翻了。** 这种"保留代码但标注作废"的做法，是这个仓库最值得学的东西——它让你不会照着废案做。

---

## A.5 明确不采纳的部分

| 不采纳项 | 原因 |
|---|---|
| `src-tauri/resources/cslol-dll-legacy.dll`（582144 字节，SHA-256 `bd5f1a7b33b5ba984e2eb2474ea0ec60d9bb815e3c5367479c07310bcb0af4cd`） | **闭源第三方二进制**。仓库以 GPL-3.0 发布，但这个 DLL 不在 `public/third-party-licenses.json` 里（该清单只有 LeagueToolkit / mimir 等 Rust 依赖的条目），`LTK-PATCHER-LICENSE.md` 只覆盖 `ltk_patcher_*`，**覆盖不到这个文件**。它的来源、许可与再分发条件在仓库内无法确认——**（待补充：该 DLL 的原始项目、许可证、作者授权）** |
| 静态写入方案（`static_swap`） | 已被 ADR-0058/0059 推翻。`static_swap/mod.rs` 仍在代码里，照抄会重蹈它踩过的坑（改游戏档案导致客户端启动失败） |
| "换肤只改本地显示所以安全"的隐含推论 | 作者已明确否认（见 A.3）。且 ADR-0059  Consequences 自己写着 *"The swap shows on the reader's own screen alone"* —— 这是**效果范围**的说明，不是**检测风险**的说明，两者不能混用 |
| 它的版本号体系 | 见 A.6 冲突项 |

## A.6 与已核实的上游 R3nzSkin / 本方案文档的差异与冲突（不得直接照搬）

> 按补充要求第 4 条单独列出。**每一条都是"两个来源不能同时成立"，必须选一个或分别处理。**

### 冲突 1：技术路线根本对立（最重要）

| 维度 | R3nzSkin（本方案主线） | VinciSkin |
|---|---|---|
| 换肤原理 | 注入 DLL，改**运行中进程内存**的 `model`/`skin`/`gear` | 注入 DLL，**重定向文件读取**到预置的 overlay 目录 |
| 版本敏感面 | 15 条特征码 + 10 类偏移 + 结构体布局 + ABI | **无**（不需要任何偏移或特征码） |
| 国服主要障碍 | 特征码必须从国服运行时 dump 提取；ACE 壳使磁盘静态分析不可行 | 游戏 high integrity，必须提权注入；游戏需在注入前启动 |
| 改版后典型故障 | 特征码失效 → 扫描循环卡死 | 资源格式/哈希表变更 → 内容不显示 |
| 支持范围 | 英雄 + 小兵 + 防御塔 + 饰品 + 野怪 | **仅英雄皮肤**（`overlay/skins.rs` 无 ward/turret/minion 路径，已核实） |

**结论：这不是"改几行"能融合的。** 若采纳 VinciSkin 路线，等于放弃 R3nzSkin 的内存模型重写；若坚持 R3nzSkin，则 VinciSkin 只能提供 A.4 的注入与数据源借鉴。**两者不能同时"照搬"。**

### 冲突 2：国服游戏完整性——影响 R3nzSkin 注入器可行性

VinciSkin 记录国服 `integrity=high`（ADR-0059）。R3nzSkin 注入器用 `PROCESS_ALL_ACCESS` + `NtCreateThreadEx`。**若该记录对当前国服版本仍成立，R3nzSkin 注入器在不提权时必然失败。** 这与"R3nzSkin 注入器加了 RequireAdministrator 就够"的直觉相反——manifest 提权与目标进程完整性级别是两件事，**必须在你的机器上实测确认**（列入待确认 Q11）。

### 冲突 3：版本号体系不一致（不可推断映射）

同一时间窗口出现两套编号：

- 国服官网与官方公告：`Ver 26.23`（2026-11-18 更新公告）
- VinciSkin 内部：`16.17` / `16.19`（`problems/tables/binfile_migration_16.17.8087655.jsonl`、`notices.json`、`version.rs` 测试用例）
- hydy100 fork 的 Release：`16.13` / `16.22.1` / `16.23`（2026-11 发布）

`26.23` 与 `16.23` 在时间上几乎重合，**但我没有找到任何一方明确写出两者对应关系**。**（待补充：国服客户端版本号与 Riot/社区 16.x 编号的官方映射）** 本文档因此一律以国服官网的 `26.23` 为准，不写映射。

### 冲突 4：`cslol-dll-legacy.dll` 的开源状态

VinciSkin 主仓 GPL-3.0，但核心注入 DLL 是预编译二进制且许可未在仓库内声明。**这与"参考开源项目"的前提有张力**——不能说"参考了 VinciSkin 的注入实现"，因为那部分实现不可见。只能参考它的**宿主侧逻辑**（`vinciskin-injector`，Rust，开源可读）。

### 冲突 5：ADR 内部自相矛盾（读的时候必须注意）

`docs/adr/0056` 正文有一句 *"The game's archive loader does not check it: the overlay route has fed the game archives with no valid signature for years, so a rewritten archive mounts."* —— 但同一篇的 Status 已标 `Superseded`，且 0059 已把"写档案"整条废弃。**这句关于"签名不校验"的断言是 2026-09-30 的观察，不能当作当前事实引用。**

---

## A.7 对本文档主方案的具体修订建议

基于以上借鉴，主文档（`国服适配方案.md`）应做如下增补，**均已标注优先级**：

| 优先级 | 修订点 | 依据 |
|---|---|---|
| P0 | 第三节 M1 补一条：注入前先确认游戏进程完整性级别，注入器必须以同级（管理员）运行；`Win32=5` 是完整性拒绝，不是特征码错误 | A.4 借鉴 1 |
| P0 | 第四节 D3 自检增加"注入是否真的完成初始化"判据，不能以"挂钩成功"当成功 | A.4 借鉴 2 |
| P1 | 第四节构建步骤前增加"注入必须在游戏启动之前开始"的前置说明 | `docs/releases/1.23.2.md` 已知问题 |
| P1 | D1 注入器改造：改为「按进程名找进程 → 只取该进程的顶层窗口 → `WM_NULL` 1s 应答 → 才挂钩 → 失败重试 5 次」 | `vinciskin-injector/src/main.rs:166-190, 263-319, 475-493` |
| P2 | 第二节 C5 增加降级数据源：`translateString` 失败时回落腾讯 CDN 表 | A.4 借鉴 4 |
| P2 | D1 注入器路径解析：`GetCurrentDirectoryW` 改为注册表 `SOFTWARE\Tencent\LOL` + WeGame 目录扫描 | A.4 借鉴 3 |

---

## A.8 待补充清单（本文档无法回答的缺口）

| # | 缺口 | 为什么补不了 |
|---|---|---|
| V1 | `cslol-dll-legacy.dll` 的原始项目、许可证、作者授权 | 仓库内无声明；二进制不可读出来源 |
| V2 | 国服 `integrity=high` 这条记录对 **2026-12 的 26.23 版本**是否仍成立 | ADR-0059 写于 2026-10-12，之后国服有版本更新；需在你的机器上用 Process Explorer 或 `GetProcessMitigationPolicy` 实测 |
| V3 | VinciSkin 在国服 26.23 上是否真能用 | 需实跑；作者自认最新注入链路"未经过大范围验证" |
| V4 | `26.23` ↔ `16.x` 的官方映射 | 双方均未写明 |
| V5 | VinciSkin 是否有过封号报告 | 仓库 5 个 open issue 未逐一核实；作者 README 只说"个人测试一个月无异常" |
| V6 | 该 DLL 的 `CreateFileA` 重定向是否会被 ACE 的文件完整性校验命中 | 检测机制闭源，任何断言都是猜测 |

---

## A.9 引用索引（均可在本工作区复核）

| 结论 | 来源 |
|---|---|
| 国服注册表发现 | `vinci/crates/vinciskin-cn/src/install/tencent.rs:11, 79-93` |
| 国服 CDN 数据源 | `vinci/crates/vinciskin-cn/src/catalog/gtimg.rs:10-18` |
| 版本对齐裁决 | `vinci/crates/vinciskin-cn/src/catalog/alignment.rs:47-70` |
| 173 英雄 CDN 快照 | `vinci/crates/vinciskin-cn/tests/fixtures/heroes/` |
| high integrity 与 `Win32=5` | `vinci/docs/adr/0059-the-manager-injects-a-skin-instead-of-writing-one.md` |
| 注入宿主选线程判据 | `vinci/crates/vinciskin-injector/src/main.rs:166-190, 263-319, 475-493` |
| 替换 `cslol-inj.exe` 的原因 | `vinci/docs/adr/0060-vinciskin-starts-its-own-injection-host.md` |
| 宿主驱动与提权 | `vinci/src-tauri/src/patcher.rs:1-20` |
| 闭源 DLL 与嵌入 | `vinci/src-tauri/src/patcher.rs:32-40`；`vinci/src-tauri/resources/cslol-dll-legacy.dll` |
| 三篇 ADR 已作废 | `vinci/docs/adr/0056-*.md`、`0057-*.md`、`0058-*.md` 的 Status 行 |
| 仅支持英雄皮肤 | `vinci/crates/vinciskin-core/src/overlay/skins.rs:1-70`（无 ward/turret/minion） |
| 作者自述风险 | `vinci/README.md`「国服说明」段 |
| 最新链路未充分验证 | `vinci/docs/releases/1.23.2.md`「已知问题」段 |
| 维护活跃度 | GitHub API `Vinnnnnci/VinciSkin`：`pushed_at=2026-11-26`、`open_issues=5`、`created_at=2026-11-12`；本地 `git log` 2026-09-01 起 40 次提交 |
| DLL 实测 API | 从 `cslol-dll-legacy.dll` 提取到 `SetWindowsHookEx` / `CallNextHookEx` / `UnhookWindowsHookEx` / `cslol_msg_hookproc` / `CreateFileA` / `cslol_init` `cslol_hook` `cslol_find` `cslol_set_config` `cslol_log_pull` |
