# Windows 版 Apple Music 专辑封面丢失排查与工具化复盘

这份复盘完整记录了从“发现现象 → 实机取证 → 定位双根因 → 连续踩坑 → 工程化做成开源小工具”的全过程，供同样遇到 Windows 版 Apple Music 灰封面的用户参考。

---

## 一、故障现象

- 环境：Windows 10/11，Microsoft Store 版官方 Apple Music（`AppleInc.AppleMusicWin`）
- 症状：资料库中**超过 1/3 的专辑封面长期显示灰色音符占位块**；重启客户端、重新登录、等待数周、甚至等待微软商店升级版本都无法恢复。
- 反常点：新歌偶尔能刷出封面，但那批变灰的老封面永远不回来。

---

## 二、排查路径与证据链

在放弃“清空缓存重下”或“重装软件”等暴力方案后，直接从本地资料库、运行日志与二进制枚举三处交叉取证：

### 1. 盘点 `artwork.sqlite` 与磁盘缓存
- 数据库共 `4,502` 条封面记录（映射 `6,581` 首曲目）：
  - `status = 1 (Cached)`：`3,600` 条，磁盘 `artwork/` 目录文件 **100% 完好（约 836 MB）**。
  - `status = 5 (Error)`：**`902` 条**，影响 **`2,278` 首曲目（占全库 34.6%）**。
    - `location_type = 4`（云资料库 Artwork Token）失败 `585 / 643`（`91%`）。
    - `location_type = 2`（直链 `is1-ssl.mzstatic.com`）失败 `317` 条。
- 抽检 `status = 5` 对应的直链 URL：**10 / 10 全部返回 `HTTP 200 image/jpeg`**，说明苹果服务器资源完全正常。

### 2. 对齐状态机枚举与历史备份
- 从 `AMPLibraryAgent.exe` 中的 `ArtworkCacheStatus` 枚举表确认状态含义：
  - `1 = Cached`
  - `2 = InProgress`
  - `3 = Missing`
  - `4 = Groomable`
  - `5 = Error`
- 结合 `AMPLibraryAgent` ETW 日志与 38 天前的历史库备份对比：
  - 客户端启动时会触发 `RestartImageDataDownloadForCacheStatus`，**仅重新下载 `status = 2 (InProgress)`**（日志记录曾一次性拉回 `342 / 342` 张）。
  - 而 **`status = 5 (Error)` 从未被重试**：38 天内 `901 / 907` 条错误记录零恢复。

### 3. 定位触发 `status = 5` 的两个网络诱因
- **诱因 A · Fake-IP DNS 遗漏**：代理工具开启 `TUN + Fake-IP` 时，`fake-ip-filter` 放行了 `+.apple.com`，却漏掉了苹果图片 CDN `+.mzstatic.com`，导致域名解析出 `198.18.x.x` 假 IP。在节点切换、重启内核或并发拉图波动时，旧映射失效导致请求失败并被永久标记为 `status = 5`。
- **诱因 B · UWP 回环隔离**：微软商店版运行在 Windows AppContainer 沙箱中，默认禁止访问 `127.0.0.1`。只要临时切换过系统代理且未开启回环豁免，拉图请求会被系统直接拒绝并写死为 `status = 5`。

---

## 三、修复实测结果

采用**非破坏性外科修复**（安全关闭进程 → 备份数据库 → 将 `status = 5` 改回 `2` → 启动 Apple Music 自动重拉）：

- **5 秒内**：317 张直链封面 100% 拉回。
- **25 秒内**：`897 / 902` 张封面恢复（`Cached` 从 `3,600` 飙升至 `4,497`），磁盘图片文件 `+897` 张，`status = 5` 归零，原本的 836 MB 缓存分毫不损。

---

## 四、工具化过程中踩到的真实坑（以及如何彻底解决）

如果只是跑完一次 SQL 就结束，远远达不到可以上架 GitHub 的水准。在实际使用中先后暴露出 **4 个非常有价值的工程问题**：

### 坑 1：`.cmd` 启动脚本 + `chcp 65001` + LF 换行引发命令截断
- **现象**：双击运行报错 `'ic' 不是内部或外部命令`。
- **根因**：`.cmd` 文件用了 Unix 换行符（`LF`）并包含中文 `title`。Windows `cmd.exe` 在执行 `chcp 65001` 切换为 UTF-8 后按字节回读下一行时发生偏移错位，直接把 `title Apple Music ...` 从中间劈开。
- **解决方案**：
  - 双击入口 `scripts/Revive-AppleMusic-Artwork.cmd` 强制 **纯 ASCII + Windows `CRLF`（`\r\n`）** + `set "PYTHONUTF8=1"`。
  - 增加 `.gitattributes` 锁死 `*.cmd` / `*.bat` / `*.ps1` 为 `eol=crlf`。
  - 在 GitHub Actions CI 中自动校验 `.cmd` 字节是否为纯 ASCII 且无混用换行符。

### 坑 2：每次运行都显示“修复了 5 条”的死循环
- **现象**：第一轮修完后还剩 `5` 条 `status = 2`，此后每次运行脚本都以为还有 5 张封面待拉取并反复拉起 Apple Music。
- **根因**：排查最新 ETW 日志发现报错：
  ```text
  AssetDownloadInfo - attempt to create eCloudArtworkToken location type with no ref items! (status:-50)
  ```
  这 5 条记录在 `item_to_artwork` 映射表中已经不存在——它们是**以前从曲库删除歌曲后，客户端忘了同步删除的孤儿残留记录**。
- **解决方案**：
  - 所有统计与 `5 -> 2` 解锁均加上 `EXISTS (SELECT 1 FROM item_to_artwork ...)` 引用校验。
  - 对无曲目引用的 `status IN (2, 5)` 孤儿死记录同时清理 `artwork_source` 与 `cache_items`（保留可选开关 `--no-clean-orphans`）。
  - 清理后二次运行立即输出“无需修复”，真正实现**幂等**。

### 坑 3：用户开启 UWP 回环豁免后误以为“把代理拖卡了”
- **现象**：勾选 Apple Music UWP 回环豁免后体感网页变卡，怀疑是豁免导致死循环。
- **核实结果**：`CheckNetIsolation` 只是一个防火墙放行标记，本身不产生流量；实际内核活跃连接无回环异常，真正原因是时间点巧合撞上了代理内核冷启动 DNS 重建与当前节点拥堵（同一批节点测速显示部分节点超时、当前节点首包延迟偏高）。
- **工具设计决策**：工具**绝不擅自修改**用户的代理配置或防火墙规则；`diagnose` 只做只读检测与清晰建议，把网络修改权完全交还用户。

### 坑 4：安全边界与微软商店自动更新兼容性
- **风险**：直接改写第三方应用 SQLite 数据库，最怕 WAL 未落盘损坏库、或未来大版本更新改表结构导致误写。
- **解决方案**：
  - 先优雅执行 `taskkill /IM AppleMusic.exe` 等待 WAL 落盘，再兜底清理残留进程。
  - 备份同时打包 `artwork.sqlite` + `-wal` + `-shm`，自动轮转保留最近 3 份，提供 `backups` 与 `restore` 回滚命令（回滚前还会先拍一份安全快照）。
  - 读写前均执行 `verify_schema()` 严格校验核心表与列是否存在。
  - 动态通过 `Get-AppxPackage` 解析 `PackageFamilyName` 生成 AUMID，不写死版本号路径。
  - 写入包在 `BEGIN IMMEDIATE` 事务内，提交后立即运行 `PRAGMA integrity_check`。

---

## 五、从个人脚本到开源工具的演进

| 维度 | 初版临时脚本 | v1.0 Python 开源版 | v2.0 纯 C11 单文件版 |
| :--- | :--- | :--- | :--- |
| 运行依赖 | Python 3.x | Python 3.9+（零第三方包） | **无**（系统自带 `winsqlite3.dll` + WinHTTP + Winsock2） |
| 形态与分发 | 单文件散放音乐目录 | `src/` 包 + `.cmd` 入口 | 单文件静态编译 `.exe`（零外部 DLL） |
| 路径处理 | 依赖默认路径 | 自动探测 + `--db` | 全程宽字符 UTF-8↔UTF-16 + URI 百分号编码 + `--db` |
| 进程控制 | `taskkill` | `taskkill` 先柔后刚 | 原生 `EnumWindows`/`WM_CLOSE` → `Toolhelp32` |
| 诊断能力 | 仅打印一行统计 | 只读 `diagnose` + JSON | 原生 Winsock2 Fake-IP + WinHTTP 抽检 + JSON |
| 备份与回滚 | 仅自动备份 | `-wal`/`-shm` 轮转 + `restore` | `-wal`/`-shm` 轮转 + `restore`（含快照） |
| 启动可靠性 | 曾踩 CRLF/中文坑 | ASCII+CRLF `.cmd` | 原生 `.exe` + `GetConsoleProcessList` 双击自动驻留 |
| 测试覆盖 | 手动 `--dry-run` | Python `unittest` | 纯 C `test_am_artwork_reviver.exe` + CLI 冒烟测试 |
