# 发布到 GitHub Releases：操作手册

> 面向仓库维护者。目标：让用户**不用装 Visual Studio、不用编译**，
> 直接从 Releases 页面下载一个 zip 就能用。

---

## 一、整体流程

```
1. 构建         tools\proxy\build_proxy_full.bat clean
                tools\proxy\build_proxy_full.bat
2. 静态验证     tools\proxy\build_loadtest.bat
                artifacts\_tools\loadtest_full.exe        → 5/5 PASS
3. 定版本       VERSION 文件写 tag（如 v1.0.0）
4. 打包         tools\release\package_release.bat
                → artifacts\release\R3nzSkin-CN-v1.0.0.zip
                → artifacts\release\SHA256SUMS.txt
5. 提交         git add -A && git commit
6. 打 tag       git tag v1.0.0 && git push origin main --tags
7. 发 Release   GitHub 网页：Draft a new release
                选 tag v1.0.0，上传 zip 与 SHA256SUMS.txt
8. 交叉验证    另找一台没有 VS 的机器，下载 zip 按说明装一次
```

第 8 步不是形式。**发布会话里能跑通，不代表用户能跑通**——
路径、权限、杀软拦截都只在下游暴露。

---

## 二、逐步操作

### 2.1 构建并验证

```powershell
cd C:\Users\wang\Desktop\R3nzSkin

cmd /c "tools\proxy\build_proxy_full.bat clean"
cmd /c "tools\proxy\build_proxy_full.bat"
```

必须看到：

```
BUILD OK -> ...\artifacts\proxy\hid.dll
  hid.dll  1740800 bytes
```

> 字节数不必完全一致（改代码会变），但 `BUILD OK` 与文件名必须对。

然后跑加载测试：

```powershell
cmd /c "tools\proxy\build_loadtest.bat"
cmd /c "artifacts\_tools\loadtest_full.exe"
```

必须看到：

```
pass=5 fail=0
VERDICT: PASS - merged DLL loads and forwards correctly.
```

**这一步不通过就不要打包。** 发布一个加载失败的 `hid.dll` 会让用户的
游戏输入失效——比不发布严重得多。

### 2.2 定版本号

编辑仓库根目录的 `VERSION`：

```
v1.0.0
```

约定：`v主.次.修订`，与 git tag 完全一致。
`package_release.bat` 不带参数时就读这个文件。

版本号怎么升：

| 情况 | 建议 |
|---|---|
| 修 bug、改判据 | 升修订号：`v1.0.1` |
| 加功能（新皮肤类别等） | 升次版本：`v1.1.0` |
| 不兼容变更（配置格式、安装方式） | 升主版本：`v2.0.0` |

### 2.3 打包

```powershell
cmd /c "tools\release\package_release.bat"
```

或者显式指定 tag：

```powershell
cmd /c "tools\release\package_release.bat v1.0.1"
```

产物：

| 文件 | 用途 |
|---|---|
| `artifacts\release\R3nzSkin-CN-<tag>.zip` | **上传这个** |
| `artifacts\release\SHA256SUMS.txt` | **也上传这个**（三行：`hid.dll`、注入程序 exe、zip 的哈希） |

zip 内恰好五个文件：

| 文件 | 说明 |
|---|---|
| `hid.dll` | 产物本体 |
| `R3nzSkin注入程序.exe` | 图形界面注入程序（源码/构建产物名 `keepalive.exe`，打包时改名） |
| `README-使用方法.md` | 安装/卸载/排错，中文 |
| `安装说明.txt` | 最短安装步骤（防用户不看长文档） |
| `LICENSE` | MIT，上游许可要求 |

> 脚本会检查构建是否陈旧：只要有任何 `.cpp`/`.hpp` 比 `hid.dll` 新，
> 就会**自动重建 `hid.dll`**（再继续打包）；重建失败则中止。zip 由
> `tools\release\make_zip.ps1` 逐个显式写入，并在写完后**重新打开压缩包
> 校验 `hid.dll` 与 `.exe` 都在**；校验失败会删除坏 zip 并报错，避免出现
> "打包成功但包里没有 exe"。

### 2.4 提交并打 tag

```powershell
git add -A
git commit -m "release: v1.0.0"
git tag v1.0.0
git push origin main
git push origin v1.0.0
```

> **tag 必须与 zip 文件名里的版本一致。** 用户按 tag 找包，对不上就找不到。

### 2.5 在 GitHub 上发 Release

1. 打开 `https://github.com/2094016541/R3nzSkin/releases`
2. 点 **Draft a new release**
3. **Choose a tag** → 选刚推的 `v1.0.0`
4. **Release title**：`v1.0.0`
5. **Describe this release**：建议模板见下
6. **Attach binaries**：拖入
   - `artifacts\release\R3nzSkin-CN-v1.0.0.zip`
   - `artifacts\release\SHA256SUMS.txt`
7. 点 **Publish release**

### 2.6 Release 说明模板

```markdown
## 安装

1. 下载下方 `R3nzSkin-CN-v1.0.0.zip`
2. 解压
3. 关闭游戏，把 `hid.dll` 复制到游戏的 `Game` 目录
   （默认类似 `D:\Game\weGameApps\英雄联盟\Game\`）
4. 启动游戏，进对局，按 `Insert` 打开菜单

卸载：删除游戏 `Game` 目录下的 `hid.dll`。

详细说明见压缩包内 `README-使用方法.md`。

## 校验（可选）

`SHA256SUMS.txt` 里有两行：

- `hid.dll` —— 装完后可以核对这一行
- `R3nzSkin-CN-v1.0.0.zip` —— 解压前就可以核对

命令：

    certutil -hashfile "R3nzSkin-CN-v1.0.0.zip" SHA256

## 本版变更

- （在此列出用户可感知的变化）

## 已知限制

- 只改本机显示，其他玩家看不到你的皮肤
- 小兵/防御塔/野怪换肤需进对局且单位已刷出
- 在 ACE 检测范围内，无法保证不被封号，且换小号不构成隔离
```

---

## 三、为什么这样打包

| 决定 | 原因 |
|---|---|
| 打成 zip，不直接传 `hid.dll` | 浏览器会把裸 `hid.dll` 改名成 `hid.dll (1)`，杀软也可能就地替换。zip 里文件名固定，README 跟着走 |
| 校验文件放在 zip **外面** | 校验清单若在 zip 内，被篡改时会连同清单一起改，等于没校验 |
| 提供 `安装说明.txt` | 实测多数用户不会打开长 markdown，最短步骤必须一眼可见 |
| 强制 ASCII + CRLF 的 `.bat` | `cmd.exe` 按 OEM 码页逐字节解析批处理。UTF-8 中文串里的字节可能被读成引号，导致后半行被当成命令执行——本脚本初版就这样失败过 |
| 中文文件名放进 `.ps1` | `.ps1` 由 PowerShell 解析，能正确处理 CJK；只需存成 **UTF-8 with BOM**（Windows PowerShell 5.1 无 BOM 时按 GBK 读，会乱码打不开文件） |

### 工具自检

改过打包脚本后跑这两个检查，它们会指出编码/换行问题：

```powershell
C:\Python314\python.exe tools\release\normalize_bat.py "tools\release\*.bat"
C:\Python314\python.exe tools\release\ensure_ps1_bom.py "tools\release\*.ps1"
```

两个都应输出 `[ OK ]`。修复用 `--apply`。

---

## 四、常见问题

| 现象 | 原因 | 处理 |
|---|---|---|
| `RELEASE PACKAGING FAILED` + `stale build` | 有源码比 DLL 新 | 重新构建 |
| 打包脚本报 `'lease:' is not recognized` 之类 | `.bat` 含非 ASCII 或 LF 换行 | 跑 `normalize_bat.py --apply` |
| `missing source: ...娴ｈ法鏁...` | `.ps1` 缺 UTF-8 BOM | 跑 `ensure_ps1_bom.py --apply` |
| zip 名是 `R3nzSkin-CN-.zip` | `VERSION` 为空或 tag 参数没传 | 检查 `VERSION` 内容 |
| 压缩包内没有 exe / `[FAIL] zip verification failed` | 阶段目录缺 exe 或压缩包写入异常 | 看 `[1/4] staging` 是否列出 `R3nzSkin注入程序.exe`；`make_zip.ps1` 会删掉坏 zip 并报错 |
| 用户报告"解压后没有 hid.dll" | 杀软删了 | 让用户在杀软隔离区恢复，或加白名单 |
| 用户装了但游戏起不来 | 路径不对 / DLL 与游戏版本不符 | 让用户删掉 `hid.dll` 跑客户端修复，再用对应版本的包 |

---

## 五、发布前检查表

- [ ] `build_proxy_full.bat clean` + 重建，输出 `BUILD OK`
- [ ] `loadtest_full.exe` → `pass=5 fail=0`
- [ ] `VERSION` 内容与要打的 tag 一致
- [ ] `package_release.bat` 输出 `RELEASE OK` 且 `make_zip.ps1` 显示 `verified 5 entries, exe: R3nzSkin注入程序.exe`
- [ ] zip 内恰好 5 个文件（含 `.exe`），`hid.dll` 非 0 字节
- [ ] `SHA256SUMS.txt` 三行（hid.dll / 注入程序 exe / zip），第 1 行与 `artifacts\proxy\hid.dll` 的哈希一致
- [ ] `git status` clean，tag 已推送
- [ ] Release 附件两个都传了
- [ ] 在无 VS 的机器上试装一次

---

## 六、仍未自动化的事

| 项 | 现状 |
|---|---|
| CI 自动构建 + 自动发 Release | **无**。旧 CI 验证的是已删除的注入架构，已移除。当前为本地手工打包。若需要，应基于 `build_proxy_full.bat` + `loadtest_full.exe` 编写 |
| 版本号自动注入二进制 | **无**。`hid.dll` 的版本资源在 `tools\proxy\proxy.rc`，与 `VERSION` 需手工保持一致 |
| 自动生成 Release notes | **无**。用 2.6 的模板手写 |
