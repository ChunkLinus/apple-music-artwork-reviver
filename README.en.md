# Apple Music Artwork Reviver (Windows · Pure C11)

**A tiny, zero-dependency, single-binary C11 tool to diagnose and non-destructively repair missing/grayed-out album artwork in Apple Music for Windows (`AppleInc.AppleMusicWin`).**

[中文说明 (Chinese README)](README.md) · [Technical Postmortem (ZH)](docs/POSTMORTEM.md) · [Network & Proxy Guide (ZH)](docs/NETWORK_GUIDE.md)

---

## Highlights

- **Pure C11, zero external dependencies**: no Python, no bundled DLLs, no vendored multi-MB `sqlite3.c` or `zlib`. Dynamically loads Windows built-in `winsqlite3.dll` (hardened with `LOAD_LIBRARY_SEARCH_SYSTEM32`), plus native **Windows CNG (`bcrypt.dll`)** (SHA-256 & AES-128-ECB), **Winsock2** (DNS Fake-IP detection including `librarydaap.itunes.apple.com`), **WinHTTP** (controlled-concurrency direct CDN backfill & reachability probes), **Toolhelp32** / `WM_CLOSE` (graceful app shutdown), and **Shell32**.
- **Direct CDN backfill (bypasses Apple's 1,000-connection storm)**: directly fetches deadlocked/pending `DirectURL` (expanding `{w}x{h}` templates) and path-based `CloudToken` artwork over 12 threads (configurable `--concurrency 1..32`) with retries, writes atomically to `artwork/`, and checkpoint-commits `cache_items (status = 1)` without modifying `artwork_source`. Non-CDN tokens (user-uploaded 64-hex hashes, `rt.*`) and CDN failures fall back to native `status = 5 -> 2` (or pass `--unlock-only`).
- **Read-only `Library.musicdb` missing-token audit & optional cover export**: decrypts/decompresses `Library.musicdb` strictly read-only to report albums absent from `artwork.sqlite` (`catalog_replaced` vs `delisted`). On double-click, asks interactively whether to export `1200x1200` covers into `MissingArtwork\` (with `README_MISSING_COVERS.txt`); also available via `missing` and `missing --export`.
- **Non-destructive & idempotent**: preserves all `status = 1` cached artwork and disk cache files. Schema validation before read/write, rotating backups including `-wal`/`-shm` sidecars, single `BEGIN IMMEDIATE` transaction with rollback, `PRAGMA integrity_check`, and `backups`/`restore` commands.
- **Friendly UX**: double-click `am-artwork-reviver.exe` to run repair and keep the console open automatically (`GetConsoleProcessList`), or invoke from CLI with full scripting & `--json` support.

## Quick Start

```powershell
# Double-click the exe, or run from terminal:
.\build\am-artwork-reviver.exe diagnose
.\build\am-artwork-reviver.exe diagnose --check-urls 5 --json
.\build\am-artwork-reviver.exe repair --dry-run
.\build\am-artwork-reviver.exe repair
.\build\am-artwork-reviver.exe repair --unlock-only
.\build\am-artwork-reviver.exe missing
.\build\am-artwork-reviver.exe missing --export
.\build\am-artwork-reviver.exe backups
.\build\am-artwork-reviver.exe restore
```

## Build & Test

Requires MinGW-w64 (`gcc`) or MSVC on Windows 10/11:

```powershell
# Make
make
make test

# Or CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

## Disclaimer & License

Only inspects and safely updates local `artwork.sqlite` cache status fields on the user's machine. Not affiliated with Apple Inc. Licensed under the [MIT License](LICENSE).
