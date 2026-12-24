# Apple Music Artwork Reviver (Windows · Pure C11)

**A tiny, zero-dependency, single-binary C11 tool to diagnose and non-destructively repair missing/grayed-out album artwork in Apple Music for Windows (`AppleInc.AppleMusicWin`).**

[中文说明 (Chinese README)](README.md) · [Technical Postmortem (ZH)](docs/POSTMORTEM.md) · [Network & Proxy Guide (ZH)](docs/NETWORK_GUIDE.md)

---

## Highlights

- **Pure C11, zero external dependencies**: no Python, no bundled DLLs, no vendored multi-MB `sqlite3.c`. Dynamically loads Windows built-in `winsqlite3.dll` (hardened with `LOAD_LIBRARY_SEARCH_SYSTEM32`), plus native **Winsock2** (DNS Fake-IP detection), **WinHTTP** (CDN `HTTP 200` spot-check), **Toolhelp32** / `WM_CLOSE` (graceful app shutdown), and **Shell32**.
- **Non-destructive & idempotent**: preserves all `status = 1` cached artwork and disk cache files. Only resets referenced `status = 5 (Error)` entries back to `status = 2 (InProgress)` and cleans orphaned dead `status IN (2, 5)` rows (opt-out via `--no-clean-orphans`).
- **Safety first**: schema validation before read/write, rotating backups including `-wal`/`-shm` sidecars, single `BEGIN IMMEDIATE` transaction with rollback, `PRAGMA integrity_check`, and `backups`/`restore` commands.
- **Friendly UX**: double-click `am-artwork-reviver.exe` to run repair and keep the console open automatically (`GetConsoleProcessList`), or invoke from CLI with full scripting & `--json` support.

## Quick Start

```powershell
# Double-click the exe, or run from terminal:
.\build\am-artwork-reviver.exe diagnose
.\build\am-artwork-reviver.exe diagnose --check-urls 5 --json
.\build\am-artwork-reviver.exe repair --dry-run
.\build\am-artwork-reviver.exe repair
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
