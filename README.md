# Apple Music Artwork Reviver (Windows · Pure C11)

**纯 C11 编写、零第三方依赖、单文件绿色 `.exe`：无损诊断并修复 Windows 微软商店版 Apple Music 专辑封面大面积变灰 / 永久丢失问题。**

[English README](README.en.md) · [技术复盘 (Postmortem)](docs/POSTMORTEM.md) · [网络与代理防复发指南](docs/NETWORK_GUIDE.md)

---

## v2.1 新特性

- **受控并发直下回填（彻底解决 `CloudToken` 大库复发）**：苹果 `AMPLibraryAgent.exe` 会将全部 `CloudToken` 塞进单次巨型 DAAP POST 请求并以硬编码 `1000` 并发拉图，导致大库大量复发 `status = 5`（下架/跨区老歌更会被直接判死刑）。新版工具内置 **12 线程（可配 `1..32`）WinHTTP 直下引擎**（自动展开 `{w}x{h}` 模板 URL、直拼路径型 `CloudToken`），计算大写 SHA-256（系统 `bcrypt.dll`）、解析 JPEG/PNG 尺寸，原子写入 `artwork/` 并每 50 张事务提交回 `cache_items (status = 1)`；极少数非路径 token（如用户自传 64 位 hex、`rt.*`）与 CDN 失败项自动回退原生 `5 -> 2`。
- **只读扫描 `Library.musicdb` 缺失 token 专辑**：部分专辑因版权方换源重新上架，苹果云端会丢失 `cloud-artwork-token`（在 `artwork.sqlite` 里完全无记录）。工具**严格只读**解密解析 `Library.musicdb`，精准区分「换源可恢复」与「已彻底下架」两类专辑并给出恢复方案，绝不修改主资料库。
- **可选高清封面导出（双击交互询问 + `missing --export`）**：双击运行结束后若发现换源丢失封面专辑，会主动询问是否将 `1200x1200` 高清封面导出到 `MissingArtwork\` 目录（含 `README_MISSING_COVERS.txt` 说明与逐张 `[OK]`/`[FAIL]` 结果），方便保留播放次数手动右键「属性 → 插图」替换。
- **诊断增强**：`diagnose` 新增 `librarydaap.itunes.apple.com` Fake-IP DNS 检测、`{w}x{h}` 模板 URL 展开抽检，以及只读 `Library.musicdb` 缺失封面汇总。

---

## 为什么值得用纯 C 编写？

- **真正零依赖**：不要求安装 Python，也不打包任何第三方 DLL 或几 MB 的 `sqlite3.c`——直接安全调用 Windows 10/11 系统自带的 **`winsqlite3.dll`**、**`bcrypt.dll`**、**Winsock2** 与 **WinHTTP**（含内置纯 C RFC 1950/1951 zlib 解压器）。
- **单文件极小体积**：MinGW-w64 `-O2 -static -s` 编译后仅 **约 100 KB**，下载即双击运行。
- **更稳的底层安全边界**：
  - 全程严格 `UTF-8 ↔ UTF-16` 宽字符路径处理，兼容中文用户名与空格路径（含完整 URI 百分号编码）。
  - 优雅退出使用原生 `EnumWindows` + `WM_CLOSE` 让 `AMPLibraryAgent` 落盘 WAL，再通过 `Toolhelp32` 清理残留进程。
  - 编译开启 `-std=c11 -Wall -Wextra -Wpedantic -Werror`，零警告。
  - 自带双击驻留检测（`GetConsoleProcessList`）：直接双击 `.exe` 会在结束后交互询问导出（如有）并等待按回车；命令行调用则不阻塞立刻退出。

---

## 故障根因速览

这不是磁盘被清理，而是 **Apple Music Windows 版（`AppleInc.AppleMusicWin`）的 SQLite 状态死锁机制**叠加网络/代理环境波动：

1. `artwork.sqlite` 的 `cache_items.status` 枚举：
   - `1 = Cached`（已缓存）
   - `2 = InProgress`（启动时**会自动重试**）
   - `3 = Missing`
   - `4 = Groomable`
   - `5 = Error`（**永不自动重试**）
2. 常见诱因：Clash/Mihomo 开启 `fake-ip` 时漏掉了 `+.mzstatic.com`（解析出 `198.18.x.x`），或使用系统代理（`127.0.0.1`）时未开启 Apple Music 的 UWP 回环豁免。
3. **隐藏衍生坑**：删歌后可能遗留没有 `item_to_artwork` 引用的 `status IN (2, 5)` 孤儿记录，导致每次启动后台报 `no ref items! (status:-50)`。

### 真实实测案例（脱敏）

| 指标 | 修复前 | 修复后（25 秒实测） |
| :--- | :---: | :---: |
| `status = 1 (Cached)` 已缓存封面 | `3,600`（836 MB 原样保留） | `4,498` |
| `status = 5 (Error)` 死锁封面 | `902`（影响 `2,278` 首歌，占全库 `34.6%`） | `0` |
| 已删曲目孤儿残留（`status:-50`） | `5` | `0` |
| `PRAGMA integrity_check` | `ok` | `ok` |

---

## 快速开始

### 方式一：直接双击运行

直接双击编译好的 **`am-artwork-reviver.exe`**：
1. 自动读取 `artwork.sqlite` 统计当前状态；
2. 仅当存在死锁（`status = 5`）或死孤儿残留时：优雅关闭 Apple Music → 备份数据库（含 `-wal` / `-shm`，自动轮转保留最近 3 份）→ 解锁并清理 → `PRAGMA integrity_check` 校验；
3. 自动拉起 Apple Music 并实时监控最多 30 秒的恢复进度。

### 方式二：命令行使用

```powershell
# 1. 只读全面诊断（数据库 + Fake-IP DNS + UWP 回环豁免 + Library.musicdb 缺失检测）
.\build\am-artwork-reviver.exe diagnose

# 额外使用 WinHTTP 抽检 5 条直链封面是否 HTTP 200（自动展开 {w}x{h}，可选 --json）
.\build\am-artwork-reviver.exe diagnose --check-urls 5 --json

# 2. 演练模式（只看不改）
.\build\am-artwork-reviver.exe repair --dry-run

# 3. 执行无损修复（默认直下回填，支持 --concurrency 12 / --unlock-only / --no-launch / --no-musicdb / --keep-backups 5）
.\build\am-artwork-reviver.exe repair

# 4. 查看缺失 cloud-artwork-token 的专辑并可选导出高清封面（支持 --out-dir / --country us / --json）
.\build\am-artwork-reviver.exe missing
.\build\am-artwork-reviver.exe missing --export

# 5. 查看或回滚备份
.\build\am-artwork-reviver.exe backups
.\build\am-artwork-reviver.exe restore --dry-run
.\build\am-artwork-reviver.exe restore

# 查看版本与系统 winsqlite3 运行时版本
.\build\am-artwork-reviver.exe --version
```

---

## 从源码编译与测试

支持 **MinGW-w64 (GCC)** + `Make` 或 `CMake`，也支持 **MSVC**：

```powershell
# 方式 A: Make
make
make test

# 方式 B: CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

所有单元测试在 `%TEMP%` 下创建临时合成 SQLite 数据库，**绝不触碰你真实的 Apple Music 资料库**。

---

## 目录结构

```text
src/
  sqlite_shim.h / sqlite_shim.c    # 安全加载系统 winsqlite3.dll（防 DLL 劫持）
  platform_win.h / platform_win.c  # UTF-8/16、路径探测、CNG SHA-256/AES、原子写、WM_CLOSE/Toolhelp32、UWP 检测
  db.h / db.c                      # Schema 守卫、统计、直链展开、批量回填、WAL 轮转备份/回滚、事务修复
  inflate.h / inflate.c            # 纯 C11 RFC 1950/1951 zlib 解压器（含 Adler-32 校验）
  fetcher.h / fetcher.c            # 受控并发 WinHTTP 直下引擎、JPEG/PNG 解析与分批落盘回填
  musicdb.h / musicdb.c            # 只读 Library.musicdb 扫描、iTunes Lookup 批量查询与封面导出
  diagnostics.h / diagnostics.c    # Winsock2 Fake-IP 检测（含 librarydaap）、WinHTTP CDN 抽检
  main.c                           # CLI 子命令、JSON 输出、双击交互导出询问与驻留
tests/
  test_main.c                      # 纯 C 单元测试与 CLI 端到端冒烟测试
docs/
  POSTMORTEM.md                    # 完整排障历程、踩坑复盘与 C 重写记录
  NETWORK_GUIDE.md                 # Clash Verge / Mihomo 防复发配置指南
CMakeLists.txt
Makefile
```

---

## 免责声明与协议

本工具仅针对用户本机 `artwork.sqlite` 的封面缓存状态字段进行备份与无损重置，不涉及 DRM 绕过、音频下载或任何云端账号接口操作。与 Apple Inc. 无关。

基于 [MIT License](LICENSE) 开源。
