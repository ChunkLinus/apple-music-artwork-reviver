# Apple Music Artwork Reviver

一个用来排查和修复 Windows 版 Apple Music（微软商店版 `AppleInc.AppleMusicWin`）专辑封面变灰、一直加载不出来的小工具。

[English](README.en.md) · [排查与原理记录](docs/POSTMORTEM.md) · [代理环境配置参考](docs/NETWORK_GUIDE.md)

---

## 这个工具能做什么

Windows 版 Apple Music 封面变灰，常见有三种情况，这个工具分别对应处理：

1. **修复 `artwork.sqlite` 里卡住的封面（`status = 5` / `2`）**
   - 备份 `artwork.sqlite`（含 `-wal` / `-shm`），优先通过受控并发（默认 12 线程）直接从苹果图片 CDN 下载封面并写回本地缓存目录和数据库，尽量绕开大曲库下客户端高并发请求容易重新失败的问题。
   - 对于无法直接拼接 CDN 地址的记录（比如用户自传封面的 64 位 hash、`rt.*` 或直连下载失败的条目），退回把 `status = 5` 改成 `2`，交给 Apple Music 启动后自行重试。
   - 顺带清理已删曲目遗留的孤儿失败记录（`item_to_artwork` 里已无引用的 `status IN (2, 5)` 条目）。
   - 已正常缓存的 `status = 1` 记录和磁盘图片文件不会主动删除。

2. **只读排查 `Library.musicdb` 里缺失封面元数据的专辑**
   - 有些灰封面在 `artwork.sqlite` 里根本没有记录（常见于版权方换源重新上架或曲目下架，云端丢失了 `cloud-artwork-token`）。
   - 工具会**只读**解析 `Library.musicdb`，把这类专辑按「换源后仍有目录 ID」和「已下架/无目录 ID」分别列出来。
   - 对于还能查到目录 ID 的专辑，支持通过 iTunes Lookup 接口批量导出封面图片到 `MissingArtwork\` 目录（附带说明文件），方便保留播放次数手动右键「属性 → 插图」添加，或者直接在客户端删掉专辑重新添加。

3. **只读诊断（`diagnose`）**
   - 查看 `artwork.sqlite` 各类状态统计和磁盘缓存大小。
   - 检查 `is1-ssl.mzstatic.com`、`itunes.apple.com`、`librarydaap.itunes.apple.com` 是否解析到了代理 Fake-IP（`198.18.x.x`）。
   - 检查微软商店版 Apple Music 是否开启了 UWP 回环豁免，可选抽检几条 CDN 链接能否正常返回 `HTTP 200`，并汇总 `Library.musicdb` 缺失情况。

### 它做不到的事情

- **不会修改 `Library.musicdb`**：主资料库带加密且结构复杂，改动风险高，因此换源丢失封面的专辑不会自动修复，只能手动换图或重新添加。
- **无法找回彻底下架的封面**：如果曲目已下架且没有可用的目录 ID，或者 iTunes 商店接口查不到对应记录，导出阶段会跳过或标为失败。
- **依赖当前网络能访问苹果服务器**：如果本机代理或 DNS 本身连不上 `is1-ssl.mzstatic.com` / `itunes.apple.com`，下载与导出会失败，建议先运行 `diagnose` 检查网络。

---

## 基本原理

Apple Music 的本地封面缓存由资料库目录下的 `artwork.sqlite` 和 `artwork/` 文件夹管理：

- `cache_items.status` 常见状态值：`1 = Cached`（已缓存）、`2 = InProgress`（启动时客户端会尝试重新下载）、`3 = Missing`、`4 = Groomable`、`5 = Error`（**客户端不会自动重试**）。
- 网络波动、代理 Fake-IP 映射失效或 UWP 无法访问本机代理端口时，拉图失败会被记成 `status = 5`，之后即使网络恢复也一直保持灰色。
- 曲库较大时，即便把 `status = 5` 改回 `2`，`AMPLibraryAgent.exe` 也会把所有待拉取的 `CloudToken` 一次性发往 `cloud-artwork-info` 并发起高并发下载，容易再次超时写回 `status = 5`。因此新版默认改为先由工具限速直连拉取，拉不到的再交给客户端。
- 另一小部分封面缺失是因为 `Library.musicdb` 中曲目丢失了 `cloud-artwork-token`，客户端压根不会为它们创建 `artwork.sqlite` 映射。

更详细的排查过程见 [docs/POSTMORTEM.md](docs/POSTMORTEM.md)。

---

## 使用方法

### 方式一：直接双击运行

在 [Releases](../../releases) 下载 `am-artwork-reviver.exe` 后直接双击：

1. 自动定位默认资料库里的 `artwork.sqlite` 并打印当前统计；
2. 如果检测到 `status = 5` 或待处理条目：关闭 Apple Music → 备份数据库（默认轮转保留最近 3 份）→ 限速直连拉取封面 → 剩余条目改回 `status = 2` 并清理孤儿记录 → 校验数据库完整性 → 启动 Apple Music；
3. 结束后只读扫描 `Library.musicdb`，若发现缺少封面元数据的专辑会列出原因和清单，并询问是否导出可找回的封面图片（输入 `y` 回车导出，直接回车跳过）。

### 方式二：命令行使用

```powershell
# 1. 只读诊断（数据库状态 + DNS Fake-IP + UWP 回环 + Library.musicdb 汇总）
.\am-artwork-reviver.exe diagnose

# 额外抽检 5 条封面链接是否可达（支持 --json 输出）
.\am-artwork-reviver.exe diagnose --check-urls 5 --json

# 2. 演练模式（只读检查，不关软件、不改文件）
.\am-artwork-reviver.exe repair --dry-run

# 3. 执行修复（可调并发数 --concurrency 1..32，或 --unlock-only 仅改状态不直连下载）
.\am-artwork-reviver.exe repair
.\am-artwork-reviver.exe repair --concurrency 8
.\am-artwork-reviver.exe repair --unlock-only

# 4. 单独查看或导出 Library.musicdb 中缺失封面元数据的专辑
.\am-artwork-reviver.exe missing
.\am-artwork-reviver.exe missing --export
.\am-artwork-reviver.exe missing --export --out-dir D:\Covers --country us

# 5. 查看历史备份或回滚
.\am-artwork-reviver.exe backups
.\am-artwork-reviver.exe restore --dry-run
.\am-artwork-reviver.exe restore

# 查看全部参数或版本信息
.\am-artwork-reviver.exe --help
.\am-artwork-reviver.exe --version
```

---

## 从源码编译

需要 Windows 10/11 环境及 **MinGW-w64 (GCC)** 或 **MSVC**（链接系统自带的 `winsqlite3.dll`、`bcrypt.dll`、WinHTTP、Winsock2）：

```powershell
# Make (MinGW)
make
make test

# CMake (MinGW / MSVC)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

单元测试仅在 `%TEMP%` 临时目录中生成模拟数据库，不会读写本机真实的 Apple Music 资料库。

---

## 目录说明

```text
src/
  sqlite_shim.h / sqlite_shim.c    # 动态加载系统 winsqlite3.dll
  platform_win.h / platform_win.c  # 路径探测、UTF-8 控制台输出、进程启停、UWP 检查、SHA-256/AES
  db.h / db.c                      # 数据库统计、URL 展开、分批回填、WAL 备份/回滚、状态重置
  inflate.h / inflate.c            # zlib 解压（用于只读解析 Library.musicdb）
  fetcher.h / fetcher.c            # 多线程 WinHTTP 封面拉取与图片尺寸校验
  musicdb.h / musicdb.c            # Library.musicdb 只读扫描与 iTunes Lookup 封面导出
  diagnostics.h / diagnostics.c    # DNS Fake-IP 检查与 CDN 链接抽检
  main.c                           # 命令行入口、参数解析与交互提示
tests/
  test_main.c                      # 单元测试与 CLI 冒烟测试
docs/
  POSTMORTEM.md                    # 排查记录与原理说明
  NETWORK_GUIDE.md                 # 代理环境配置参考
CMakeLists.txt
Makefile
```

---

## 免责声明与协议

本工具仅读写本机 `artwork.sqlite` 缓存数据库及 `artwork/` 缓存目录，对 `Library.musicdb` 仅做只读解析；不涉及 DRM 绕过或音频文件下载，与 Apple Inc. 无关。操作前建议留意自动生成的备份文件，也可先用 `--dry-run` 确认情况。

基于 [MIT License](LICENSE) 开源。
