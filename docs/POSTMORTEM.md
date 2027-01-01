# Windows 版 Apple Music 封面丢失排查记录

记录一下定位 Windows 微软商店版 Apple Music（`AppleInc.AppleMusicWin`）封面变灰原因的过程，以及 v2.0 → v2.1 两次针对不同情况的处理思路，方便同样遇到问题的人对照参考。

---

## 一、问题现象

环境为 Windows 10/11 微软商店版 Apple Music，实际遇到的灰封面大致分三类：

1. **大量老专辑变灰**：资料库里三分之一以上的专辑长期显示灰色音符占位，重启软件、重新登录、等待版本更新都不会恢复；新加的歌偶尔能出封面。
2. **大曲库修复后反复变灰**（网友反馈）：5 万多条曲目映射、数千张封面失败的资料库，把状态重置后只能拉回几百张，剩下上千张几秒内又重新失败。
3. **极少数专辑怎么修都不回来**：数据库里显示 0 个错误，但客户端界面里依然有几张专辑是灰的。

---

## 二、原因拆解

### 1. `artwork.sqlite` 的 `status = 5` 状态死锁

打开资料库目录下的 `artwork.sqlite`，结合磁盘 `artwork/` 目录、`AMPLibraryAgent.exe` 内部枚举与 ETW 日志，确认了状态含义：

- `1 = Cached`（已缓存）
- `2 = InProgress`（启动时会触发 `RestartImageDataDownloadForCacheStatus` 自动重试）
- `3 = Missing`
- `4 = Groomable`
- `5 = Error`（**不会自动重试**）

在我本机最初的资料库里，有 `3,600` 张已缓存封面（约 836 MB，文件完好），另有 `902` 条记录停在 `status = 5`（影响 `2,278` 首曲目）。随机抽检这些失败记录对应的 `is1-ssl.mzstatic.com` 直链，全部正常返回 `HTTP 200`。对比 38 天前的备份，907 条 `status = 5` 里有 901 条一直没动过，说明失败一次后客户端就不再重试了。

常见触发 `status = 5` 的两个网络环境原因：
- **代理 Fake-IP 漏配**：代理开启 TUN + Fake-IP 时，如果 `fake-ip-filter` 漏掉 `+.mzstatic.com` 或 `+.itunes.apple.com`，域名会解析到 `198.18.x.x`，切节点或内核重启导致映射失效时请求直接失败。
- **UWP 回环限制**：微软商店应用运行在 AppContainer 沙箱内，默认不能连本机 `127.0.0.1`。切换系统代理但没开 UWP 回环豁免时，拉图请求会被系统拦掉并写死为 `status = 5`。

**衍生小坑（孤儿记录）**：第一轮把 `status = 5` 改成 `2` 后，有 5 条记录一直卡在 `2` 降不下来。查日志看到反复打印：
```text
AssetDownloadInfo - attempt to create eCloudArtworkToken location type with no ref items! (status:-50)
```
原因是这些记录对应的歌早就从曲库里删掉了，`item_to_artwork` 里已经没有映射，但 `cache_items` 和 `artwork_source` 里还留着。因此在统计和修复时需要过滤 `item_to_artwork` 引用，并清理无引用的死记录。

---

### 2. 大曲库下 `CloudToken` 反复回落 `status = 5`（v2.1 跟进）

v2.0 发出后，有曲库较大的用户反馈：原本有 7,600 多条失败记录（其中 `CloudToken` 占 5,200 多条），跑完解锁后只拉回一部分，第二轮仍有 2,035 条 `CloudToken` 错误，拉回 907 张后其余 1,512 条又全部变回 `status = 5`。

反汇编分析 `AMPLibraryAgent.exe`（`1.1795.15106.0`）的相关流程后，发现两个客户端本身的限制：
1. **单次巨型请求 + 硬编码高并发**：`StartArtworkInfoStoreRequest` 会把所有待处理的 `CloudToken` 一次性塞进单个不分页的 DAAP POST 请求（发往 `librarydaap.itunes.apple.com/.../cloud-artwork-info`）；同时下载器 `AssetDownloader::Setup` 硬编码了 `0x3e8`（1,000）的并发上限。曲库一大，并发请求很容易超时或被限流。
2. **下架/跨区曲目直接写死 `status = 5`**：`ProcessCloudAssetResponseData` 收到空字典响应时，会直接把对应条目写回 `status = 5`（实测网友反馈截图里的几首单曲在国区 iTunes API 确实返回 0 条结果）。

进一步核查本地 `artwork.sqlite` 后发现：
- 绝大多数 `location_type = 4`（`CloudToken`）的 `location` 字段本身就是 `is1-ssl.mzstatic.com/image/thumb/` 下的相对路径（例如 `Music126/v4/.../cover.jpg`、`Features/...`、`Music/y2005/...`），可以直接拼接为 `https://is1-ssl.mzstatic.com/image/thumb/<token>/1200x1200bb.jpg` 下载，连部分已下架老歌的 CDN 原图链接依然返回 `HTTP 200`。
- `cache_items.image_hash` 实测为图片原始字节的大写 SHA-256，本地文件命名格式为 `<artwork_id>_sk<size_kind>.jpeg`（或 `.png`）。
- 只有极少数（约 1%～2%）是用户自传封面的 64 位 hex 哈希或 `rt.*` 标识，不能直接拼 CDN。

因此 v2.1 改为：**优先由工具以可控并发（默认 12 线程，支持 `1..32`）直接从 CDN 下载图片、校验 JPEG/PNG 尺寸、计算 SHA-256、原子写盘并每 50 条提交一次 `cache_items`（保留原 `artwork_source` 不变）**；少数非 CDN token 和下载失败项再退回 `5 -> 2` 交给客户端。

---

### 3. 少数专辑完全不在 `artwork.sqlite` 里（v2.1 跟进）

在我自己电脑上，所有 `artwork.sqlite` 里的 `status = 5` 清零后，仍有几张专辑（如《郊游》、《天边》等）显示灰色音符。检查数据库发现它们压根不在 `item_to_artwork` 映射表里。

对比旧备份并解析同目录下的 `Library.musicdb` 后找到原因：
- `Library.musicdb` 头部为 `hfma`，前一段密文用固定密钥做 AES-128-ECB 解密后是 zlib 压缩流，解压后包含专辑表（`lama`/`iama`）和曲目表（`ltma`/`itma`）。
- 对比旧备份里曾正常关联过的一张专辑，发现版权方重新上架/替换专辑后，Apple 云端资料库会把曲目重新绑定到新的目录 ID（保存在 `boma[1]` 中，`boma[56]` 仍有 `redownload-params`），保证歌曲还能继续播放，但经常会丢掉 `cloud-artwork-token`。
- 没有 `cloud-artwork-token`，客户端就不会在 `artwork.sqlite` 中为该曲目建记录，界面上就永远是灰色。另一类则是已经下架、连目录 ID 都没有的曲目。

考虑到 `Library.musicdb` 是主资料库，直接修改加密二进制文件风险不可控，v2.1 选择**严格只读解析**：
- 交叉比对 `Library.musicdb` 与 `artwork.sqlite`，筛出整张专辑都未映射的条目，区分「版权换源（仍有目录 ID）」与「已下架/无目录 ID」（同一专辑里只要有一首歌有映射，Apple Music 会借图显示，这类混合专辑不计入缺失）。
- 对有目录 ID 的专辑，提供可选导出功能：批量查 iTunes Lookup API（默认先查 `cn`，未命中回退 `us`），把封面图片下到 `MissingArtwork\` 目录。用户可以自己右键专辑「属性 → 插图」手动贴图（保留播放次数和歌单顺序），或者嫌麻烦直接删掉专辑重加。

---

## 三、工程实现上的几个注意点

做这个小工具时顺手处理了几个实际踩过的坑：

1. **安全退出与备份**：直接改写正在运行的 SQLite WAL 数据库容易出问题，所以写入前先给 `AppleMusic.exe` 发 `WM_CLOSE` 等它把 WAL 落盘，再清理残留的 `AMPLibraryAgent.exe`；备份时连同 `-wal`、`-shm` 一起拷贝，默认轮转保留最近 3 份，并保留 `restore` 回滚命令（回滚前先做一份快照，回滚后校验完整性失败会自动撤回）。
2. **表结构检查**：读写前先校验 `cache_items`、`artwork_source`、`item_to_artwork` 的关键字段，防止未来 Apple Music 改表结构导致误写。
3. **不擅自改系统网络设置**：此前有用户开了 UWP 回环豁免后赶上代理节点卡顿，误以为是回环导致的问题。工具本身只做只读检测和提示，不改动用户的代理或防火墙配置。
4. **Windows 终端中文兼容**：早期的 `.cmd` 包装脚本在 `chcp 65001` 下踩过 LF 换行导致命令被截断的坑；现在的二进制在输出到真实控制台时直接走 `WriteConsoleW`（按 UTF-8 字符边界分块），重定向到管道或 `--json` 时输出原始 UTF-8 字节流，避免旧版 `cmd.exe` 乱码或截断。
