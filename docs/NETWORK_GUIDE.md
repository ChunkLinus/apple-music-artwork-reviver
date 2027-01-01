# 网络与代理防复发配置指南（Clash Verge / Mihomo）

本工具**不会擅自修改**你的 Clash、Mihomo 或 Windows 防火墙配置。如果你长期使用代理工具并想彻底避免 Apple Music 再次出现 `status = 5` 灰封面，可以按下面两步手动加固。

---

## 第一步：将苹果图片 CDN 加入 `fake-ip-filter`

### 为什么要改？

当代理工具运行在 **TUN + Fake-IP** 模式时，请求 `is1-ssl.mzstatic.com`、`librarydaap.itunes.apple.com` 或 `itunes.apple.com` 会先拿到一个 `198.18.x.x` 段的**假 IP**。苹果客户端底层网络库会长时间复用连接与 DNS 缓存；如果 `fake-ip-filter` 漏掉了 `+.mzstatic.com` 或 `+.itunes.apple.com`，一旦切换节点、重启内核或高并发拉图波动，旧的假 IP 映射失效就会导致封面请求失败并被永久标记为 `status = 5`。

> **提示**：v2.1 的 `diagnose` 会同时检查 `is1-ssl.mzstatic.com`、`itunes.apple.com` 与 `librarydaap.itunes.apple.com`（云资料库封面 Token 依赖域名），并自动展开 `{w}x{h}` 模板 URL 进行抽检。

### 怎么改？（Clash Verge Rev 全局扩展脚本示例）

在 **Clash Verge → 订阅（Profiles）→ 全局扩展脚本（Global Extend Script）** 中追加：

```js
function main(config) {
  config.dns = config.dns || {};
  const filter = Array.isArray(config.dns["fake-ip-filter"])
    ? config.dns["fake-ip-filter"]
    : [];

  const appleDomains = [
    "+.mzstatic.com",
    "+.itunes.apple.com",
    "+.music.apple.com",
  ];

  for (const domain of appleDomains) {
    if (!filter.includes(domain)) {
      filter.push(domain);
    }
  }

  config.dns["fake-ip-filter"] = filter;
  return config;
}
```

保存后重新应用订阅或重启内核即可。

### 怎么验证生效？

运行本工具的只读诊断：

```powershell
am-artwork-reviver diagnose
```

或直接在终端执行：

```powershell
nslookup is1-ssl.mzstatic.com
```

- 生效前：返回 `198.18.x.x`（Fake-IP）
- 生效后：返回真实公网 IP（不再以 `198.18.` 开头）

---

## 第二步：开启 Apple Music UWP 回环豁免（仅使用系统代理时必需）

### 为什么要改？

微软商店版 Apple Music 运行在 Windows AppContainer 沙箱内，系统默认禁止它访问 `127.0.0.1`。

- 如果你**全程只开 TUN 模式**：一般不会触发该问题。
- 如果你**偶尔会切换系统代理（`127.0.0.1:7897`）**：没有回环豁免时，Apple Music 和后台 `AMPLibraryAgent` 无法连上本机代理端口，拉图会直接失败并写入 `status = 5`。

### 怎么开启？

- **图形界面**：Clash Verge → 设置 → 系统设置 → **UWP 工具** → 勾选 `Apple Music`（`AppleInc.AppleMusicWin`）→ 保存。
- **命令行（管理员终端）**：
  ```powershell
  CheckNetIsolation LoopbackExempt -a -n=AppleInc.AppleMusicWin_nzyj5cx40ttqa
  ```

### 开启 UWP 豁免会导致网速变卡吗？

**不会。** `CheckNetIsolation` 只是一个防火墙放行标记，不会产生额外流量，也不会造成回环死循环。如果开启后感觉变卡，通常是同时发生了内核重启后的 DNS 冷启动或当前节点本身拥堵，建议检查节点延迟与 `tun.stack`（`mixed` 通常比 `gvisor` 更轻快）。

---

## 如果不想改代理配置，可以只用修复工具吗？

**完全可以。** 只要在当前网络能够正常访问苹果 CDN 时直接双击 `am-artwork-reviver.exe`（或在终端运行 `am-artwork-reviver repair`），就能把偶发掉线的封面无损救回，已缓存的封面不会受任何影响。
