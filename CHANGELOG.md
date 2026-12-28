# Changelog

All notable changes to this project are recorded here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/).

## [1.2.1] - 2026-12-28

### Changed
- **Relay mode now takes the Windows proxy with it.** Turning the relay on also points `ProxyEnable`/`ProxyServer` at `127.0.0.1:<port>`, so Chrome, Edge and every other app that follows the Windows proxy go through the relay without any per-app setup. Turning it off, closing the app, or switching back to *System proxy* restores the previous `ProxyEnable`, `ProxyServer` and `ProxyOverride` exactly as they were, including a proxy that pointed somewhere else.
- The previous values are also written to `settings.ini`, so if the app is killed while the relay is on, the next start puts the Windows proxy back instead of leaving the machine pointed at a dead relay.
- The status card says when Windows refused the proxy write, so the relay can still be used with a hand-set proxy.
- Telegram Desktop and Firefox work through the system proxy again, because the address Windows is pointed at is now `127.0.0.1` and never changes. Both need one thing once: *Use system proxy settings* instead of a custom proxy. The custom `127.0.0.1:8080` setting stays as the fallback for a build that ignores the system proxy.

## [1.2.0] - 2026-12-28

### Added
- **Local relay mode.** The app can now run a small proxy on `127.0.0.1` that forwards plain HTTP and HTTPS (`CONNECT`) to the phone's proxy. Apps that keep their own proxy settings, Telegram Desktop and Firefox in particular, are pointed at `127.0.0.1:8080` once and keep working when the phone's address changes, because the relay looks the upstream up again for every new connection.
- A **Mode** selector (System proxy / Local relay) in the Advanced card, remembered in `settings.ini`.
- The status card now shows the address in use and the state of the other mode as well, so it is never ambiguous what is on.
- `relay.c` and `relay.h`, with a headless test harness (`run-tests.sh`) that CI runs on every push: HTTP forwarding, `CONNECT` tunnelling, a 4 MB streamed body, 30 simultaneous connections, a missing upstream, the upstream changing mid-run, and the port being released on stop.

### Changed
- **Test connection** goes through the relay when relay mode is on, so it tests the path the apps actually use.
- The window is slightly taller, with a Mode row and a third status line.

### Fixed
- Removed a leftover no-op file open in the settings writer.

## [1.1.0] - 2026-12-16

### Changed
- Renamed the project from TetherProxy to TetherVPN, so the name says what it does: share your phone's VPN with your PC. The executable is now `TetherVPN.exe` and settings live in `%APPDATA%\TetherVPN`.

## [1.0.1] - 2026-12-16

### Changed
- Releases are now built by GitHub Actions from the source in this repository, so the binaries are reproducible and provably match the code. The built executables are no longer committed to the repo.

### Added
- Code signing policy and uninstall sections in the README.

## [1.0.0] - 2026-12-15

### Added
- One-button toggle for the Windows system proxy.
- Automatic default-gateway detection for phone tethering, plus a custom server mode.
- Port field, bypass list (`ProxyOverride`) and a connection test.
- Copy address to clipboard.
- Contact-the-developer link and an About box.
- Settings remembered in `%APPDATA%\TetherVPN\settings.ini`.
- x64 and x86 builds, MIT license, GitHub Actions build workflow.

### Fixed

- Gateway detection rejects `0.0.0.0`, loopback, link-local, multicast and broadcast addresses, and prefers an adapter that has its own IPv4 address. Without this, some machines produced a proxy address of `0.0.0.0:8080`.
- The Server field holds only the host, with the port in its own field, and a saved address containing a port is cleaned on startup.
