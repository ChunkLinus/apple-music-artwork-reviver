# 代理与网络配置参考（Clash Verge / Mihomo）

本工具**不会修改**你的 Clash、Mihomo 或 Windows 防火墙配置。如果你长期使用代理工具，且频繁遇到 Apple Music 封面反复变灰（`status = 5`），可以参考下面两步排查网络环境。

---

## 一、将苹果域名加入 `fake-ip-filter`

### 原因

代理运行在 **TUN + Fake-IP** 模式时，请求 `is1-ssl.mzstatic.com`、`librarydaap.itunes.apple.com` 或 `itunes.apple.com` 会拿到 `198.18.x.x` 段的虚拟 IP。苹果客户端底层会较长时间复用连接和 DNS 缓存；如果 `fake-ip-filter` 漏掉了相关域名，切换节点、重启内核或高并发拉图时旧映射失效，就容易触发请求失败并被记成 `status = 5`。

> 运行 `am-artwork-reviver diagnose` 会同时检查上述三个域名是否返回 Fake-IP。

### 配置示例（Clash Verge Rev 全局扩展脚本）

在 **Clash Verge → 订阅（Profiles）→ 全局扩展脚本（Global Extend Script）** 中加入：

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

保存后重新应用配置或重启内核即可。

### 验证方式

运行只读诊断：

```powershell
am-artwork-reviver diagnose
```

或执行：

```powershell
nslookup is1-ssl.mzstatic.com
```

不再返回 `198.18.x.x` 即表示已生效。

---

## 二、开启 Apple Music UWP 回环豁免（仅使用系统代理时需要）

### 原因

微软商店版 Apple Music 运行在 Windows AppContainer 沙箱内，系统默认禁止它访问 `127.0.0.1`。

- 全程只用 **TUN 模式**：通常不受影响。
- 使用 **系统代理（如 `127.0.0.1:7897`）**：没有开启回环豁免时，Apple Music 和 `AMPLibraryAgent` 无法连接本机代理端口，拉图会直接失败并写入 `status = 5`。

### 开启方式

- **图形界面**：Clash Verge → 设置 → 系统设置 → **UWP 工具** → 勾选 `Apple Music`（`AppleInc.AppleMusicWin`）→ 保存。
- **命令行（管理员权限）**：
  ```powershell
  CheckNetIsolation LoopbackExempt -a -n=AppleInc.AppleMusicWin_nzyj5cx40ttqa
  ```

### 会不会拖慢网速？

不会。`CheckNetIsolation` 只是放行本机回环访问的权限标记，本身不产生流量。如果开启后感觉变卡，通常是内核重启后的 DNS 冷启动或当前代理节点延迟高所致。

---

## 不改代理配置能直接用工具吗？

可以。只要当前网络能正常访问苹果 CDN（可用 `diagnose --check-urls 5` 测一下），直接运行 `am-artwork-reviver.exe` 就能把已卡住的封面重新拉取回来；只是以后如果代理再次波动导致拉图失败，可能还需要再跑一次。
