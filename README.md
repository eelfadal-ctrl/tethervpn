# TetherVPN

**Share your phone's VPN with your Windows PC, in one click.**

You tether your phone, the phone is running a VPN or tunnel (v2rayNG, Clash Meta, FlClash, Every Proxy and similar), and the PC gets internet. But the PC does not get the tunnel: Windows keeps sending its traffic straight out over the tethered connection, unencrypted and unrouted, while everything on the phone goes through the VPN. The proxy your phone exposes on the local network is the way across, and pointing Windows at it by hand, then undoing it afterwards, is the annoying part.

TetherVPN does exactly that one job. It finds the phone on the network by itself, writes the proxy into Windows, and one press takes it back out. It can also run a small relay on `127.0.0.1`, for the apps that keep their own proxy settings and refuse to follow Windows.

Who it is for:

- anyone tethering a phone that runs a VPN, and wanting the PC to go through the same tunnel,
- anyone whose internet arrives through a router or box that serves a proxy on port 8080,
- anyone who toggles the Windows proxy often enough to be tired of the Settings app.

![TetherVPN](docs/screenshot.png)

## What it does

- Reads the real state from the registry and shows it plainly: on or off, and the exact address in use.
- One button toggles whichever mode you picked.
- **Two modes**: the Windows system proxy, or a local relay on `127.0.0.1` for apps that have their own proxy settings.
- **Router gateway** mode finds the default gateway by itself and uses `<gateway>:<port>`. This is the tethering case: the phone becomes the gateway, so the address is found for you.
- **Custom server** mode takes any `host:port` you type.
- **Bypass list** writes `ProxyOverride` (default `<local>`, semicolon separated).
- **Test connection** checks that traffic actually gets through before you rely on it.
- **Copy address** puts the current proxy address on the clipboard.
- Remembers your settings in `%APPDATA%\TetherVPN\settings.ini`, including the mode.

## Two modes

**System proxy** is the original one. It writes the phone's address into Windows, and every app that follows the Windows proxy setting goes through the tunnel: Chrome, Edge, and most other programs.

**Local relay** runs a small proxy inside TetherVPN, on `127.0.0.1` and nothing else, and also points the Windows proxy at it. So one button sends everything through the phone, and nothing has to be configured twice: every app that follows the Windows proxy follows the relay, at an address that never changes. Nothing ever needs the phone's address again, because the relay looks the phone up again for every new connection. It speaks plain HTTP and HTTPS: HTTPS comes in as `CONNECT`, and the relay opens the same tunnel on the phone's proxy and then copies bytes in both directions. It streams everything, so large downloads and video are not held in memory.

| | System proxy | Local relay |
| --- | --- | --- |
| What changes | `ProxyEnable` and `ProxyServer` in Windows | the same two values, pointing at `127.0.0.1`, put back when you switch the relay off |
| Who uses it | Windows and the apps that follow it (Chrome, Edge) | everything, Telegram and Firefox included, as long as the app is set to use the system proxy |
| Phone address changes | you have to turn it off and on again | nothing to do, the next connection uses the new address |
| Needs admin | no | no |

The two modes are not used at the same time: the button and the status card follow the mode you picked, and switching back to *System proxy* stops the relay and gives your Windows proxy back. The card always says what the Windows proxy is set to, so there is nothing to guess.

## How to set it up (phone to PC)

The PC needs an address and a port. The address is the phone's IP on the shared connection, and when you tether, that phone **is** the PC's default gateway, which is why TetherVPN can find it on its own. What you have to arrange on the phone is the proxy server itself.

![Setup](docs/setup.png)

### 1. Turn on LAN sharing in your phone's proxy app

| App | Where the setting is | Port to use |
| --- | --- | --- |
| [v2rayNG](https://play.google.com/store/apps/details?id=com.v2ray.ang) | Left menu, Settings, *Allow connections from LAN* | HTTP 10809, SOCKS 10808 |
| [Clash Meta for Android](https://github.com/MetaCubeX/ClashMetaForAndroid) | Settings, Override, *Allow LAN* | 7890 |
| [FlClash](https://github.com/chen08209/FlClash) | Settings, Network, *Allow LAN* | 7890 |
| [sing-box](https://play.google.com/store/apps/details?id=io.nekohasekai.sfa) | look for a *LAN* or *Allow connections from LAN* switch | shown next to the switch |
| [NekoBox](https://github.com/MatsuriDayo/NekoBoxForAndroid) | look for a *LAN* or *Allow connections from LAN* switch | shown next to the switch |
| [Karing](https://github.com/KaringX/karing) | look for a *LAN* or *Allow connections from LAN* switch | shown next to the switch |
| [Every Proxy](https://play.google.com/store/apps/details?id=com.gorillasoftware.everyproxy) | *Server* tab, *HTTP Proxy* | your choice, 8080 by default |

### No LAN switch in your app? Use Every Proxy

Many tunnel apps cannot share at all. [HTTP Injector](https://play.google.com/store/apps/details?id=com.evozi.injector) and HTTP Custom, for example, share through *Tethering tools, Hotshare*, which starts the phone's own hotspot instead of serving a proxy on a port, so TetherVPN has nothing to point Windows at.

In that case, install [Every Proxy](https://play.google.com/store/apps/details?id=com.gorillasoftware.everyproxy) next to your VPN and switch on *HTTP Proxy* in its *Server* tab. Every Proxy runs as an ordinary app on the phone, so its own traffic goes through the VPN like everything else on the device, and it hands the PC a normal HTTP proxy on the local network. For most people this is the simplest route: it works with any tunnel app, and it does not depend on whether that app has a LAN switch.

If Every Proxy says **"Port 8080 is not available"**, something else on the phone already owns that port. Either your VPN can share on its own (use it directly instead), or give Every Proxy a different port and enter that same port in TetherVPN.

### 2. Connect the phone to the PC

USB tethering or the phone's hotspot, either is fine.

### 3. Point Windows at it

Open TetherVPN, leave **Mode** on *System proxy*, leave **Source** on *Router gateway*, set **Port** to the port from step 1, and press **Turn proxy on**. The window fills in the address it used, so you can see exactly what the PC is pointed at. Press **Test connection** if you want to be sure traffic is flowing.

### 4. Telegram and Firefox: leave them on the system proxy

Switch **Mode** to *Local relay*, keep the port at `8080`, and press **Turn relay on**. The card shows `127.0.0.1:8080`, the phone address it forwards to, and the Windows proxy now pointing at the relay, so everything on the PC goes through the phone.

This is the route to use first for Telegram and Firefox too, because it needs no address in either app and never goes stale:

**Telegram Desktop**

1. Settings, then **Advanced**.
2. **Connection type**, then **Use system proxy settings**.
3. Quit Telegram properly, then open it again. Right-click its icon in the notification area, next to the clock, and choose **Quit Telegram**, or open the **☰** menu and choose **Quit Telegram**. Closing the window only hides it: Telegram keeps running in the background with the old proxy, which is why it can look like the setting did nothing.

**Firefox**

1. Settings, search for `proxy`, open **Network Settings**, then **Settings...**
2. Choose **Use system proxy settings**. On a normal install this is already selected.
3. OK. Firefox picks the change up as soon as you press OK.

Nothing else to set. The address those apps see is `127.0.0.1`, which the relay keeps, so when the phone comes back with a different address nothing needs changing anywhere.

**If an app ignores the system proxy** (an older or portable Telegram build can), point that one app at the relay by hand instead:

- Telegram Desktop: Settings, Advanced, Connection type, **Use custom proxy**, Add proxy, type **HTTP**, hostname `127.0.0.1`, port `8080`, no username or password, save, restart.
- Firefox: same Network Settings screen, **Manual proxy configuration**, HTTP Proxy `127.0.0.1`, Port `8080`, tick **Also use this proxy for HTTPS**.

Both routes go through the same relay, so use whichever the app respects. From then on you only press **Turn relay on** and **Turn relay off**.

Turning the relay off, or closing TetherVPN, puts your Windows proxy back exactly as it was before: if it was off, it goes back to off, and if it pointed somewhere else, it goes back to that.

If an app stops loading pages while the relay is on, press **Test connection**: it now goes through the relay itself, so a failure means the phone's proxy is not answering, not that the app is misconfigured.

## Troubleshooting

**Telegram still cannot connect after you switch the relay on.**
Telegram reads the Windows proxy when it starts, so it has to be restarted properly, not just closed:

1. Right-click the Telegram icon in the notification area, next to the clock, and choose **Quit Telegram**. The **☰** menu has **Quit Telegram** too.
2. Open Telegram again.

Closing the window is not enough. Telegram keeps running in the background, with the proxy it read at startup, until you quit it.

**Firefox still goes straight out, not through the phone.**
Settings, search for `proxy`, **Network Settings**, **Settings...**, and check that **Use system proxy settings** is selected, not a manual proxy and not "No proxy". A proxy extension can override this: switch it off while you test.

**Nothing on the PC has internet, and the relay is off.**
The relay is not a service, so it only runs while TetherVPN is open and switched on. After a restart, open TetherVPN and press **Turn relay on** again. If the Windows proxy was left pointing at `127.0.0.1` while the relay was off, turn the relay on and off once: that puts your previous Windows proxy back.

**The relay is on but pages do not load.**
Press **Test connection**. It goes through the relay itself, so a failure means the phone's proxy app is not answering: check that it is running and that LAN sharing is on.

## How it works

**System proxy mode**

1. **Read the state.** It reads `ProxyEnable` and `ProxyServer` from `HKCU\...\Internet Settings` every time it paints, so the window never shows a stale state, even if the proxy was changed somewhere else.
2. **Find the address.** In *Router gateway* mode it enumerates the adapters (`GetAdaptersInfo`) and takes the first real IPv4 default gateway. With USB or Wi-Fi tethering that gateway is the phone. In *Custom server* mode it uses whatever you typed.
3. **Write it.** `ProxyEnable = 1` and `ProxyServer = "<host>:<port>"`, plus `ProxyOverride` for the bypass list.
4. **Tell Windows.** `InternetSetOption(INTERNET_OPTION_SETTINGS_CHANGED)` and `INTERNET_OPTION_REFRESH`, so already-running apps pick the change up without a sign-out.
5. **Off** reverses it: `ProxyEnable = 0`, `ProxyServer` removed, same refresh.

There is no background service, no driver and no network interception: it flips the same switch you would flip by hand in Settings, Network, Proxy.

**Local relay mode**

1. **Listen.** It binds a socket to `127.0.0.1` on the port in the Port field, and nothing else on the machine can reach it.
2. **Look the phone up.** For every new connection it asks the same source logic as above for the address: the default gateway, or the custom server you typed. That is why a new phone address needs no restart.
3. **Plain HTTP** is forwarded to the phone's proxy as it arrived, with the full URL kept, on a fresh upstream connection, and the answer is streamed straight back.
4. **HTTPS** arrives as `CONNECT host:port`. The relay opens the tunnel on the phone's proxy, passes the answer back to the app, then copies bytes both ways until either side is done.
5. **Point Windows at itself.** The previous `ProxyEnable`, `ProxyServer` and `ProxyOverride` are saved, then Windows is pointed at `127.0.0.1:<port>`, so system-proxy apps join in. The saved values are also written to `settings.ini`, so if the app is killed the next start puts them back.
6. **Tidy up.** A connection that has been silent for two minutes is closed, at most 200 run at once, and pressing **Turn relay off** (or closing the window) closes the listener and every connection, gives the port back immediately, and restores the Windows proxy exactly as it was.

The relay is a few hundred lines of plain C in `relay.c`, no driver, no admin rights, no separate service.

## What it touches

Only three values, all under `HKCU\Software\Microsoft\Windows\CurrentVersion\Internet Settings`:

| Value | Written |
| --- | --- |
| `ProxyEnable` | `1` on, `0` off |
| `ProxyServer` | `<host>:<port>` on, removed off |
| `ProxyOverride` | your bypass list, removed when empty |

In *Local relay* mode it writes the same three values, pointing at `127.0.0.1`, and then puts back exactly what was there when you switch the relay off or close the app. Nothing else. No services, no drivers, no elevation, no admin prompt, no scheduled tasks, no network calls of its own except the optional connection test.

## Requirements

Windows 10 or 11. No runtime, no installer, no .NET, no PowerShell. Two builds: `x64` and `x86`.

## Install

Download `TetherVPN-x64.exe` (or `-x86`) from [Releases](../../releases) and run it. That's the whole install.

The binaries are not code-signed yet, so Windows SmartScreen will show a "Windows protected your PC" prompt on first run: **More info → Run anyway**. If Windows marks the file as coming from another computer, right-click → Properties → Unblock.

## Support

Questions, bug reports and ideas: [contact the developer on Telegram](https://t.me/fatmi24).

The same link is inside the program: the **Contact the developer** button at the bottom of the window opens the chat, and **About** shows the version and license.

## Build from source

Any mingw-w64 cross compiler works. On Linux:

```sh
sudo apt install gcc-mingw-w64-x86-64 binutils-mingw-w64-x86-64
x86_64-w64-mingw32-windres res.rc -O coff -o res.o
x86_64-w64-mingw32-gcc -O2 -s -municode -mwindows tethervpn.c relay.c res.o \
  -o TetherVPN.exe -lwininet -liphlpapi -ladvapi32 -lcomctl32 -lgdi32 -luser32 -lshell32 -lws2_32
```

Or use `./build.sh`, which builds both architectures if both toolchains are present. The GitHub Actions workflow builds both on every tag.

The relay is tested without a Windows machine, because `relay.c` also builds on Linux:

```sh
sh run-tests.sh
```

That builds the relay without the GUI and runs `relay_selftest.py` against it with a stand-in for the phone's proxy: plain HTTP forwarding, `CONNECT` tunnelling, a 4 MB body, 30 connections at once, no upstream, the upstream address changing mid-run, and the port being free again after a stop. CI runs it on every push.

## Notes and limits

- Telegram and Firefox have to be told to use the system proxy, once: their own "custom proxy" setting takes priority over the Windows one. With relay mode on, the system proxy is `127.0.0.1` and stays valid, which is why the system route is the one to use. See step 4 for the fallback if an app ignores it.
- If Windows refuses the proxy write (rare, usually a locked-down account), the relay still starts and the status card says the Windows proxy could not be set, so you can set it by hand in Settings, Network, Proxy.
- A wrong proxy address will cut your internet until you press the button again. That is what the button is for.
- The relay is not a service and not a background task: it runs only while TetherVPN is open and switched on. After a restart, or after closing the app, press **Turn relay on** again. Nothing keeps running behind your back.
- The relay only listens on `127.0.0.1`, so other machines on the network cannot use it. That is deliberate.
- Apps that use their own DNS over HTTPS inside the app (some browsers) may still resolve names themselves; the relay forwards what the app sends it.
- It only changes settings for the current user, so it never needs admin rights and cannot break another account.

## Code signing policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- Committer and reviewer: the project maintainer (GitHub [@eelfadal-ctrl](https://github.com/eelfadal-ctrl)).
- Approver: the project maintainer.
- Releases are built from source by the GitHub Actions workflow in this repository, never uploaded from a local machine.

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it. The one exception is the **Test connection** button, which the user presses deliberately: it fetches `http://www.msftconnecttest.com/connecttest.txt` through the proxy to confirm the connection works. Nothing is sent, nothing is stored, and no other request is made. The **Contact the developer** button opens a Telegram chat in your browser, only when pressed.

## Uninstall

Delete `TetherVPN.exe`. That is the whole program.

To leave Windows exactly as it was, open TetherVPN and press **Turn proxy off** first, then delete:

- the exe,
- `%APPDATA%\TetherVPN`, which only holds your saved settings.

## Contributing

Bug reports and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md). Version history is in [CHANGELOG.md](CHANGELOG.md).

## License

MIT. See [LICENSE](LICENSE).
