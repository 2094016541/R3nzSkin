# P3 注入器：使用说明

> 这一版已经**编译完成**并做了离线验证。运行时验证需要你在游戏中实测。
> 不需要你手动注入 DLL——运行一个 exe 即可。

---

## 一、产物

目录：`C:\Users\wang\Desktop\R3nzSkin\artifacts\p3-injector\`

| 文件 | 大小 | 说明 |
|---|---|---|
| `R3nzSkin_Injector.exe` | 185,856 | 注入器（x64） |
| `R3nzSkin.dll` | 484,352 | 被注入的 DLL（x64） |

**两个文件必须放在同一目录。**

---

## 二、你要做的三步

### 1. 启动注入器

双击 `R3nzSkin_Injector.exe`。

它会自己弹 UAC 请求管理员权限（因为游戏是 High 完整性），点"是"。

你会看到：

```
[inj] R3nzSkin 注入器 v0.1
[inj] 管理员权限: 是
[inj] DLL 路径: C:\...\p3-injector\R3nzSkin.dll
[inj] 正在等待 League of Legends.exe ...（先启动本程序，再启动游戏）
```

### 2. 启动游戏

照常开 WeGame / 客户端，进入任意对局（训练模式即可）。

**必须先在步骤 1 之后再启动游戏。** 顺序反了注入器会提示你重来。

### 3. 等待自动完成

```
[inj] 发现游戏 pid=4908 tid=1234
[inj] 目标窗口: League of Legends (TM) Client
[inj] 挂钩尝试 1/5 ...
[inj] 挂钩成功，等待 DLL 初始化握手 ...
[dll] ...
[inj] DLL 初始化完成（收到握手事件）。
[inj] 注入成功。日志见 %TEMP%\r3nz_sig.log
```

**DLL 由注入器自动送入游戏，你不碰任何 DLL。**

---

## 三、关键产出：扫描日志

注入成功后，扫描结果写到：

```
C:\Users\<用户名>\AppData\Local\Temp\r3nz_sig.log
```

格式（与 `sigcheck` 对齐，便于离线分析）：

```
# R3nzSkin 进程内扫描报告
# 模块基址: 0x7FF6A1B40000
# 必填缺失: 0  可选缺失: 2  整体: COMPLETE

[SIG_PLAYER] index=0 optional=0 resolved=1
  offset=0x1234567  abs=0x7FF6A1C34567
  pattern "48 8B 3D ? ? ? ? 48 3B CF" hits=1
    hit[0] rva=0x1234580
[SIG_HEROLIST] index=1 optional=0 resolved=1
  ...
```

**这个文件是我判断特征码对不对的唯一依据**，请把它贴给我（或告诉我路径我自己读）。

---

## 四、已完成的离线验证

| 验证项 | 结果 |
|---|---|
| DLL 编译 | ✅ 484,352 字节，x64 |
| 注入器编译 | ✅ 185,856 字节，x64 |
| DLL 导出符号 | ✅ `R3nzSkinHookProc` / `R3nzSkinSetHook` / `R3nzSkinStartWorker` |
| 注入器导入表 | ✅ 只有 `SetWindowsHookEx`，**无** `ReadProcessMemory` / `WriteProcessMemory` / `CreateRemoteThread` |
| 非管理员拒绝路径 | ✅ 输出中文提示，退出码 6 |
| 自动提权触发 | ✅ 检测到非管理员 → 调用 `ShellExecuteW(runas)` |
| `--help` | ✅ 正常输出 |

### 与那个可用工具的导入表对照

| API | 你的可用工具 | 我们的注入器 |
|---|---|---|
| `SetWindowsHookEx` | ✅ | ✅ |
| `ReadProcessMemory` | ❌ | ❌ |
| `WriteProcessMemory` | ❌ | ❌ |
| `CreateRemoteThread` | ❌ | ❌ |
| `OpenProcess` | ❌ | ✅（仅用于查存活状态，不读写内存） |

架构与已验证可用的工具一致。

---

## 五、尚未验证的（必须实测）

| 项 | 为什么无法离线验证 |
|---|---|
| `SetWindowsHookEx` 是否被 ACE 拦截 | 只有实际挂钩才知道 |
| `HookProc` 是否被调用 | 依赖目标线程泵消息 |
| DLL 初始化是否成功 | 依赖特征码是否命中 |
| 扫描日志是否生成 | 同上 |

**这些只能在你实测后才知道。我不会预判结果。**

---

## 六、可能的结果与含义

| 现象 | 含义 | 下一步 |
|---|---|---|
| 打印"注入成功" + 日志生成 | 路线通了 | 分析日志，确定特征码 |
| 打印"挂钩成功"但 15 秒超时 | DLL 进去了但初始化失败 | 看日志；多半是特征码全不命中 |
| `SetWindowsHookExW 失败 Win32=5` | ACE 拦截了挂钩 | 需换策略 |
| 等待 30 分钟超时 | 没找到游戏窗口 | 确认游戏在运行、窗口标题正常 |
| 游戏崩溃 | DLL 内代码出错 | 需要看崩溃转储 |

---

## 七、停止与清理

- 关闭注入器窗口，或按 `Ctrl+C`
- 已注入的 DLL 会随游戏进程退出而卸载
- 若想中途停止换肤，关掉注入器即可（DLL 仍在，但不会再挂钩新进程）

---

## 八、一句话

**你只需要：双击注入器 → 点 UAC"是" → 开游戏 → 进对局 → 把 `%TEMP%\r3nz_sig.log` 给我。**
