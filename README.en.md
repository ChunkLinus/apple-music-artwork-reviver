# Apple Music Artwork Reviver

A Windows command-line tool to diagnose and recover missing/grayed-out album artwork in the Microsoft Store version of Apple Music (`AppleInc.AppleMusicWin`).

[中文说明](README.md) · [Investigation Notes (ZH)](docs/POSTMORTEM.md) · [Proxy & Network Notes (ZH)](docs/NETWORK_GUIDE.md)

---

## What It Does

Gray album placeholders in Apple Music for Windows usually come from a few distinct causes. This tool addresses them as follows:

1. **Recover deadlocked/pending entries in `artwork.sqlite` (`status = 5` / `2`)**
   - Backs up `artwork.sqlite` (including `-wal` and `-shm` sidecars) before writing.
   - Fetches `DirectURL` (expanding `{w}x{h}` templates) and path-based `CloudToken` artwork directly from Apple's image CDN using controlled concurrency (default 12 threads, configurable `1..32`), writes files into `artwork/`, and updates `cache_items` to `status = 1` in batches. This helps avoid `AMPLibraryAgent.exe` flooding requests on large libraries and relapsing back to `status = 5`.
   - Falls back to resetting `status = 5 -> 2` for non-CDN tokens (such as 64-hex user uploads or `rt.*`) and failed downloads (or when `--unlock-only` is passed), letting Apple Music retry on launch.
   - Cleans up unreferenced dead rows (`status IN (2, 5)` no longer referenced by `item_to_artwork`) left behind after deleting tracks, while leaving existing `status = 1` cached items intact.

2. **Read-only audit of missing artwork tokens in `Library.musicdb`**
   - Some albums have no entry in `artwork.sqlite` at all—typically after a label replaces/re-releases an album and Apple Cloud Library drops `cloud-artwork-token`, or when a track is delisted.
   - Decrypts and parses `Library.musicdb` strictly **read-only** to list affected albums (`catalog_replaced` vs `delisted`).
   - Optionally queries the iTunes Lookup API to export high-res covers into a `MissingArtwork\` folder (with a guide file) so you can add them manually via *Properties → Artwork* (preserving play counts) or delete and re-add the album.

3. **Read-only diagnostics (`diagnose`)**
   - Reports `artwork.sqlite` status counts, disk cache size, DNS Fake-IP (`198.18.x.x`) checks for `is1-ssl.mzstatic.com` / `itunes.apple.com` / `librarydaap.itunes.apple.com`, UWP loopback exemption status, optional CDN spot-checks, and `Library.musicdb` missing-token counts.

### Limitations

- **Never edits `Library.musicdb`**: albums missing `cloud-artwork-token` are only reported (and optionally exported), not modified automatically.
- **Delisted albums**: tracks without a catalog ID or no longer returned by the iTunes Lookup API cannot be exported.
- **Network dependent**: direct fetch and export require working access to Apple's CDN / iTunes API from your current network or system proxy.

---

## Quick Start

Download `am-artwork-reviver.exe` from [Releases](../../releases) and double-click it, or run from PowerShell/CMD:

```powershell
# Read-only diagnostics
.\am-artwork-reviver.exe diagnose
.\am-artwork-reviver.exe diagnose --check-urls 5 --json

# Dry-run inspection (no changes)
.\am-artwork-reviver.exe repair --dry-run

# Repair artwork cache (default direct fetch; or --unlock-only)
.\am-artwork-reviver.exe repair
.\am-artwork-reviver.exe repair --concurrency 8
.\am-artwork-reviver.exe repair --unlock-only

# Audit / export albums missing cloud-artwork-token in Library.musicdb
.\am-artwork-reviver.exe missing
.\am-artwork-reviver.exe missing --export

# List or restore backups
.\am-artwork-reviver.exe backups
.\am-artwork-reviver.exe restore
```

---

## Build & Test

Requires Windows 10/11 with **MinGW-w64 (GCC)** or **MSVC** (uses built-in Windows `winsqlite3.dll`, `bcrypt.dll`, WinHTTP, and Winsock2):

```powershell
# Make (MinGW)
make
make test

# CMake (MinGW / MSVC)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

Unit tests run against temporary synthetic databases under `%TEMP%` and do not touch your real Apple Music library.

---

## Disclaimer & License

Only reads/updates local `artwork.sqlite` cache records and `artwork/` files, and reads `Library.musicdb` strictly read-only. Does not bypass DRM or download audio. Not affiliated with Apple Inc. Licensed under the [MIT License](LICENSE).
