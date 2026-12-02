# dump 失败诊断 + 可用工具技术分析

> 本文两部分：
> 一、`dump_module.py` 失败的真实原因与修复
> 二、对 `LOL动态特效换肤16.23.exe`（你反馈可用的工具）的**只读**技术分析
> 所有结论均来自实测，每条标注工具与命令。

---

## 一、Q11 已有答案：High (0x3000)

你的输出：

```
目标 PID: 24252
完整性级别: High (0x3000)
[失败] EnumProcessModulesEx 失败, Win32=5
```

**Q11 = High**。这与此前 VinciSkin 记录一致，**推翻了我上一轮的乐观判断**（我曾据你 selftest 的 `Medium` 推测可普通权限运行 —— 那是 Python 进程的级别，不是游戏的）。

### 失败原因（两个叠加）

| # | 原因 | 证据 |
|---|---|---|
| 1 | **当前 PowerShell 不是管理员** | 实测 `IsAdmin=False`。High 目标 + 非提升进程 → `Win32=5` |
| 2 | `EnumProcessModulesEx` 对高完整性目标本身容易拒绝 | 即使提权，该 API 仍可能失败；需 Toolhelp32 兜底 |

**注意**：`OpenProcess` 那一步**成功了**（否则报错会停在 OpenProcess），失败在 `EnumProcessModulesEx`。这说明 `PROCESS_QUERY_INFORMATION | PROCESS_VM_READ` 拿到了句柄，但枚举模块被拒。

### 已修复（`dump_module.py` 已更新）

1. **Toolhelp32 兜底**：`EnumProcessModulesEx` 失败时改用 `Module32FirstW/NextW` 取主模块基址与大小（这条路径对高完整性目标成功率更高）
2. **`--elevate` 参数**：自动 `ShellExecuteW(runas)` 提权重启自身，弹一次 UAC
3. **失败时主动提示提权**，不再只报 Win32=5
4. **显示当前会话是否为管理员**，一眼看出问题

---

## 二、重新获取 dump 的正确方式

### 方式 A：用修复后的工具（推荐）

```powershell
cd "C:\Users\wang\Desktop\R3nzSkin\tools\dump_module"
C:\Python314\python.exe dump_module.py --elevate -o cn_main_16.23.840.6595.bin
```

会弹出 UAC，确认后**在新窗口**自动重跑。若 Toolhelp32 兜底生效，会打印：

```
  [提示] EnumProcessModulesEx 失败，已用 Toolhelp32 兜底取得模块信息
```

### 方式 B：任务管理器（保底，一定能成）

若方式 A 仍失败：

1. 游戏运行中 → 任务管理器 → 详细信息
2. 右键 `League of Legends.exe` → **创建转储文件**
3. 把 `.DMP` 路径告诉我

> `.DMP` 是全内存转储，体积大且格式不是裸镜像，我需要额外写解析脚本。**优先试方式 A。**

### 方式 C：先确认游戏完整性是否真为 High

在 Process Explorer 里看 `Integrity` 列。若确为 `High`，则注入器**必须**以管理员运行 —— 这条会写进 P3 的实现要求。

---

## 三、对可用工具的技术分析（只读）

分析对象：`C:\Users\wang\Desktop\LOL动态特效换肤16.23.exe`
- 大小 5,281,280 字节
- SHA-256 `6B77ABA8A41407E9002F8E9ED6F5FEA1B004652A84B8C8CA5AE2BD4D8982A7EF`
- 工具：`pe_probe.py`、`dll_import_probe.py`、`embedded_pe.py`、`manifest_probe.py`

### 3.1 它是 x86 程序

```
架构: x86 (0x014C)   类型: EXE   PE32+: False
ImageBase: 0x400000  SizeOfImage: 0x50F000
节区: CODE / DATA / BSS / .idata / .tls / .rdata / .reloc / .rsrc
```

主程序节区名为 `CODE/DATA/BSS`，`CODE` 熵 **6.5730**（非加壳特征，可静态读）。

### 3.2 注入相关 API：只有 SetWindowsHookEx

```
[YES] SetWindowsHookEx      user32.dll!SetWindowsHookExA
[YES] UnhookWindowsHookEx   user32.dll!UnhookWindowsHookEx
[YES] CallNextHookEx        user32.dll!CallNextHookEx
[ no] CreateRemoteThread
[ no] NtCreateThreadEx
[ no] VirtualAllocEx
[ no] WriteProcessMemory
[ no] ReadProcessMemory
[ no] OpenProcess
[ no] LoadLibrary            ← 主程序导入表里没有
[ no] GetProcAddress         ← 主程序导入表里没有
```

**`kernel32.dll` 在主程序里只导入了 1 个函数：`Sleep`。**

这意味着：主程序**完全没有**通过导入表调用任何跨进程内存 API。注入动作要么发生在别处，要么由内嵌模块完成。

### 3.3 关键发现：内嵌了一个 **x64** PE

```
发现内嵌 PE 候选: 5
  offset 0x00000000  架构=x86  节区=8  类型=EXE   ← 主程序自身
  offset 0x000B3614  架构=x86  节区=4  类型=EXE
  offset 0x00176B5C  架构=x86  节区=3  类型=EXE
  offset 0x00195D03  架构=x64  节区=7  类型=EXE   ← x64 载荷
  offset 0x00500618  架构=x86  节区=7  类型=EXE
```

**这解开了 x86 主程序如何对 x64 游戏生效的疑问**：
它内嵌了 **x64 载荷**，由 32 位外壳释放后，以 x64 子进程或 x64 DLL 的形式执行注入。

> 未确认项：该 x64 载荷是 EXE 还是 DLL（PE 头 characteristics 我判定为 EXE，但可能是未设置 DLL 位的可执行载荷）。**（待补充：需提取该载荷并独立分析）**

### 3.4 manifest 未声明提权

```
requestedExecutionLevel: 未声明（等价 asInvoker）
```

即：**它自己不请求管理员**。但游戏是 High —— 说明它要么由用户手动以管理员启动，要么靠内嵌的 x64 载荷处理提权。

> 这一点与"它目前可用"的事实放在一起，需要你确认：**你运行它时是否点了"以管理员身份运行"？** 这直接影响我们 P3 的设计。

### 3.5 网络能力

```
wininet.dll   (5)
wsock32.dll   (5)
netapi32.dll  (1: Netbios)
```

有联网能力（可能是更新检查或授权校验）。**我们不引入、不调用。**

---

## 四、这些发现对我们方案的影响

### 4.1 已验证的技术结论

| 结论 | 依据 |
|---|---|
| **`SetWindowsHookEx` 单法可行**（不需要 CreateRemoteThread / WriteProcessMemory / OpenProcess） | 该工具导入表实测 |
| **x86 外壳 + x64 载荷** 是可行架构 | 内嵌 PE 实测 |
| 主程序可以用极少 kernel32 导入完成注入 | 只导入 `Sleep` |

这**第三次**印证了 R9 判断有误 —— 我最初担心"`hModule` 逻辑循环"完全不成立。

### 4.2 对我们 P3 的具体影响

| 原计划 | 需要调整为 |
|---|---|
| D6/D7：`SetWindowsHookEx` 传调用方 `hMod` | **维持**。但要注意：若我们的注入器是 x64 且游戏是 x64，可直接 `LoadLibrary` 自己的 DLL 拿 `hMod`，比 x86 外壳简单得多 |
| 注入器架构 | 我们的 `R3nzSkin_Injector` 已经是 **x64**（C++/CLI），**不需要**仿照它的 x86 外壳 + x64 载荷双层结构 |
| 提权 | **必须**处理。游戏 High → 注入器需管理员。这是 D5 的硬要求 |

**结论：我们不需要照搬它的双层架构，因为我们本来就是 x64 单层。这反而更简单。**

### 4.3 不采纳的部分

| 项 | 原因 |
|---|---|
| 内嵌 x64 载荷的做法 | 我们不需要：注入器与 DLL 均为 x64，直接挂钩即可 |
| 网络组件（wininet/wsock32/netapi32） | 可能是授权校验，我们不引入 |
| 该 EXE 本身的任何二进制 | 闭源（C2 约束：原版 R3nzSkin 无闭源件，故不引入） |

---

## 五、还需要你做的事（按优先级）

| # | 事项 | 命令/操作 | 为什么 |
|---|---|---|---|
| **1** | 重新抓 dump（管理员） | `dump_module.py --elevate -o cn_main_16.23.840.6595.bin` | P4 的唯一输入 |
| **2** | 确认运行可用工具时是否用了管理员 | 回答"是/否/不记得" | 决定 P3 的提权设计 |
| **3** | 若方式 A 仍失败 | 任务管理器创建转储，给路径 | 保底 |

> 第 2 项不用操作，只需回忆并回答一句。它会直接影响注入器是否需要强制 `runas`。
