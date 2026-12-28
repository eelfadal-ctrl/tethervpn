#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <wininet.h>
#include <iphlpapi.h>
#include <commctrl.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "relay.h"

#define REGPATH L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"
#define APPNAME L"TetherVPN"
#define APPVERSION L"1.2.1"
#define TELEGRAM_URL L"https://t.me/fatmi24"
#define WM_APP_HOVER (WM_APP + 1)

/* palette */
#define C_BG        RGB(244,246,249)
#define C_CARD      RGB(255,255,255)
#define C_BORDER    RGB(226,231,238)
#define C_TEXT      RGB(23,32,45)
#define C_MUTED     RGB(108,120,138)
#define C_ON        RGB(16,122,72)
#define C_OFF       RGB(176,45,45)
#define C_ACCENT    RGB(12,125,138)
#define C_ACCENT2   RGB(16,150,163)
#define C_FIELD     RGB(248,250,252)
#define C_FIELDBRD  RGB(216,223,232)

static HINSTANCE g_inst;
static HWND g_hwnd, hStatusCard;
static HWND hPrimary, hSecondary, hCombo, hServer, hPort, hBypass, hCopy, hTg, hAbout, hMode;
static HFONT fH1, fH2, fSmall, fTiny, fBtn;
static HICON g_icon;
static int g_dpi = 96;
static int g_hoverPrimary = 0, g_hoverSecondary = 0;
static wchar_t g_testMsg[256];

#define MODE_SYSTEM 0
#define MODE_RELAY  1
static int g_mode = MODE_SYSTEM;

/* what the relay dials, copied out of the window so its threads never touch it */
static int g_upCustom = 0;
static int g_upPort = 8080;
static char g_upHost[128] = {0};
static CRITICAL_SECTION g_gwLock;
static char g_gwCache[64] = {0};
static DWORD g_gwTick = 0;

/* The Windows proxy as it was before relay mode took it over, so switching
   the relay off can put back exactly what was there. Kept in settings.ini as
   well, so a crash cannot leave the machine pointed at a dead relay. */
static int g_restoreValid = 0;
static int g_restoreEnable = 0;
static int g_restoreHasServer = 0;
static char g_restoreServer[512] = {0};
static int g_restoreHasOverride = 0;
static char g_restoreOverride[1024] = {0};
static int g_proxyTakeFailed = 0;

/* last strings painted, so the status card only repaints when it changes */
static wchar_t g_lastTitle[128], g_lastDetail[700], g_lastSub[700];
static int g_lastOn = -1;

#define S(x) MulDiv((x), g_dpi, 96)
#define PT(x) (-MulDiv((x), g_dpi, 72))

/* ---------- helpers ---------- */

static void FillRoundRect(HDC dc, RECT r, int radius, COLORREF fill, COLORREF border, int bw)
{
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, bw ? bw : 1, border ? border : fill);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

static void DrawTextIn(HDC dc, const wchar_t *t, RECT r, HFONT f, COLORREF c, UINT fmt)
{
    HGDIOBJ of = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, t, -1, &r, fmt | DT_NOPREFIX);
    SelectObject(dc, of);
}

static void RegReadProxy(wchar_t *server, size_t cch, int *enabled)
{
    HKEY k; DWORD type = 0, sz = 0, en = 0;
    *enabled = 0; if (cch) server[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGPATH, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    sz = sizeof(en);
    if (RegQueryValueExW(k, L"ProxyEnable", NULL, &type, (LPBYTE)&en, &sz) == ERROR_SUCCESS) *enabled = (en != 0);
    if (cch) {
        DWORD cb = (DWORD)(cch * sizeof(wchar_t)); type = 0;
        if (RegQueryValueExW(k, L"ProxyServer", NULL, &type, (LPBYTE)server, &cb) != ERROR_SUCCESS) server[0] = 0;
        else server[cch - 1] = 0;
    }
    RegCloseKey(k);
}

/* Reads a string value and says whether it was there at all. */
static int RegReadStr(const wchar_t *name, wchar_t *out, size_t cch)
{
    HKEY k;
    int found = 0;
    out[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGPATH, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    {
        DWORD type = 0, cb = (DWORD)(cch * sizeof(wchar_t));
        if (RegQueryValueExW(k, name, NULL, &type, (LPBYTE)out, &cb) == ERROR_SUCCESS) found = 1;
        else out[0] = 0;
    }
    RegCloseKey(k);
    out[cch - 1] = 0;
    return found;
}

static int RegWriteStr(const wchar_t *name, const wchar_t *val)
{
    HKEY k;
    int ok = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGPATH, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return 0;
    if (val && val[0]) {
        ok = (RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)val,
                             (DWORD)((wcslen(val) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
    } else {
        ok = (RegDeleteValueW(k, name) == ERROR_SUCCESS) || (GetLastError() == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(k);
    return ok;
}

static int RegWriteDword(const wchar_t *name, DWORD v)
{
    HKEY k;
    int ok;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGPATH, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return 0;
    ok = (RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v)) == ERROR_SUCCESS);
    RegCloseKey(k);
    return ok;
}

static void RefreshWininet(void)
{
    InternetSetOptionW(NULL, INTERNET_OPTION_SETTINGS_CHANGED, NULL, 0);
    InternetSetOptionW(NULL, INTERNET_OPTION_REFRESH, NULL, 0);
}

static int ValidGateway(const char *g)
{
    if (!g || !g[0]) return 0;
    unsigned a, b, c, d;
    if (sscanf(g, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
    if (a > 255 || b > 255 || c > 255 || d > 255) return 0;
    if (a == 0 || a == 127 || a >= 224) return 0;          /* this-host, loopback, multicast, broadcast */
    if (a == 169 && b == 254) return 0;                     /* link-local, no gateway behind it */
    if (a == 255 && b == 255 && c == 255 && d == 255) return 0;
    if (d == 0 || d == 255) return 0;                       /* network or broadcast address */
    return 1;
}

static int GetGatewayV4(char *out, size_t cch)
{
    ULONG size = 0; IP_ADAPTER_INFO *buf, *a;
    out[0] = 0;
    if (GetAdaptersInfo(NULL, &size) != ERROR_BUFFER_OVERFLOW) return 0;
    buf = (IP_ADAPTER_INFO *)malloc(size);
    if (!buf) return 0;
    if (GetAdaptersInfo(buf, &size) != NO_ERROR) { free(buf); return 0; }
    /* prefer an adapter that actually has an IPv4 address of its own */
    for (int pass = 0; pass < 2; pass++) {
        for (a = buf; a; a = a->Next) {
            const char *g = a->GatewayList.IpAddress.String;
            const char *ip = a->IpAddressList.IpAddress.String;
            int hasIp = ip && ip[0] && strcmp(ip, "0.0.0.0") != 0;
            if (pass == 0 && !hasIp) continue;
            if (!ValidGateway(g)) continue;
            strncpy(out, g, cch - 1); out[cch - 1] = 0; free(buf); return 1;
        }
    }
    free(buf); return 0;
}

/* The relay asks for the upstream on every new connection; enumerating the
   adapters each time would be wasteful, and the phone's address rarely moves
   more than once. One second of caching is invisible to the user and keeps a
   burst of connections from piling up. */
static int GatewayCached(char *out, size_t cch)
{
    DWORD now = GetTickCount();
    int ok = 0;
    out[0] = 0;
    EnterCriticalSection(&g_gwLock);
    if (g_gwCache[0] && now - g_gwTick < 1000) ok = 1;
    else {
        g_gwCache[0] = 0;
        if (GetGatewayV4(g_gwCache, sizeof(g_gwCache))) { g_gwTick = now; ok = 1; }
    }
    if (ok) { strncpy(out, g_gwCache, cch - 1); out[cch - 1] = 0; }
    LeaveCriticalSection(&g_gwLock);
    return ok;
}

/* Called by the relay for every new connection: this is what makes a changed
   phone address take effect without restarting anything. */
static int AppUpstream(char *host, size_t cch, int *port, void *ud)
{
    char gw[64];
    (void)ud;
    if (g_upCustom) {
        if (!g_upHost[0]) return 0;
        strncpy(host, g_upHost, cch - 1);
        host[cch - 1] = 0;
        *port = g_upPort;
        return 1;
    }
    if (!GatewayCached(gw, sizeof(gw))) return 0;
    strncpy(host, gw, cch - 1);
    host[cch - 1] = 0;
    *port = g_upPort;
    return 1;
}

/* keep only the host part of "host:port", and reject obviously bad hosts */
static void CleanHost(const wchar_t *in, wchar_t *out, size_t cch)
{
    size_t i = 0;
    out[0] = 0;
    if (!in) return;
    while (in[i] && in[i] != L':' && i + 1 < cch) { out[i] = in[i]; i++; }
    out[i] = 0;
    if (!wcscmp(out, L"0.0.0.0") || !wcscmp(out, L"255.255.255.255")) out[0] = 0;
}

static void DataDir(wchar_t *out, size_t cch)
{
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH);
    if (!n || n >= MAX_PATH) { out[0] = 0; return; }
    _snwprintf(out, cch, L"%s\\TetherVPN", dir); out[cch - 1] = 0;
}

static void SettingsPath(wchar_t *out, size_t cch)
{
    wchar_t dir[MAX_PATH];
    DataDir(dir, MAX_PATH);
    if (!dir[0]) { out[0] = 0; return; }
    _snwprintf(out, cch, L"%s\\settings.ini", dir); out[cch - 1] = 0;
}

static void SaveSettings(void)
{
    wchar_t dir[MAX_PATH], file[MAX_PATH], server[128], port[16], bypass[512];
    DataDir(dir, MAX_PATH);
    if (!dir[0]) return;
    CreateDirectoryW(dir, NULL);
    SettingsPath(file, MAX_PATH);
    if (!file[0]) return;
    GetWindowTextW(hServer, server, 128);
    GetWindowTextW(hPort, port, 16);
    GetWindowTextW(hBypass, bypass, 512);
    char u1[256] = {0}, u2[32] = {0}, u3[1024] = {0};
    WideCharToMultiByte(CP_UTF8, 0, server, -1, u1, sizeof(u1), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, port, -1, u2, sizeof(u2), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, bypass, -1, u3, sizeof(u3), NULL, NULL);
    HANDLE fh = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) return;
    char buf[4096];
    int n = _snprintf(buf, sizeof(buf),
                      "server=%s\nport=%s\nbypass=%s\nsource=%d\nmode=%d\n"
                      "restore=%d\nrestore_enable=%d\nrestore_has_server=%d\nrestore_server=%s\n"
                      "restore_has_override=%d\nrestore_override=%s\n",
                      u1, u2, u3, (int)SendMessageW(hCombo, CB_GETCURSEL, 0, 0), g_mode,
                      g_restoreValid, g_restoreEnable, g_restoreHasServer, g_restoreServer,
                      g_restoreHasOverride, g_restoreOverride);
    DWORD w; if (n > 0) WriteFile(fh, buf, (DWORD)n, &w, NULL);
    CloseHandle(fh);
}

static void TrimNL(char *s) { size_t L = strlen(s); while (L && (s[L-1]=='\n'||s[L-1]=='\r'||s[L-1]==' ')) s[--L]=0; }

static void LoadSettings(void)
{
    wchar_t file[MAX_PATH];
    SettingsPath(file, MAX_PATH);
    if (!file[0]) return;
    HANDLE fh = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) return;
    char buf[4096]; DWORD got = 0;
    if (!ReadFile(fh, buf, sizeof(buf)-1, &got, NULL)) got = 0;
    CloseHandle(fh); buf[got] = 0;
    char *line = strtok(buf, "\n");
    while (line) {
        TrimNL(line);
        if (!strncmp(line, "server=", 7) && line[7]) { wchar_t w[128]; MultiByteToWideChar(CP_UTF8,0,line+7,-1,w,128); SetWindowTextW(hServer, w); }
        else if (!strncmp(line, "port=", 5) && line[5]) { wchar_t w[16]; MultiByteToWideChar(CP_UTF8,0,line+5,-1,w,16); SetWindowTextW(hPort, w); }
        else if (!strncmp(line, "bypass=", 7)) { wchar_t w[512]; MultiByteToWideChar(CP_UTF8,0,line+7,-1,w,512); SetWindowTextW(hBypass, w); }
        else if (!strncmp(line, "source=", 7)) { int s = atoi(line+7); SendMessageW(hCombo, CB_SETCURSEL, s == 1 ? 1 : 0, 0); }
        else if (!strncmp(line, "mode=", 5)) { int m = atoi(line+5); g_mode = (m == 1) ? MODE_RELAY : MODE_SYSTEM; SendMessageW(hMode, CB_SETCURSEL, g_mode, 0); }
        else if (!strncmp(line, "restore=", 8)) g_restoreValid = atoi(line+8) ? 1 : 0;
        else if (!strncmp(line, "restore_enable=", 15)) g_restoreEnable = atoi(line+15) ? 1 : 0;
        else if (!strncmp(line, "restore_has_server=", 19)) g_restoreHasServer = atoi(line+19) ? 1 : 0;
        else if (!strncmp(line, "restore_server=", 15)) strncpy(g_restoreServer, line+15, sizeof(g_restoreServer)-1);
        else if (!strncmp(line, "restore_has_override=", 21)) g_restoreHasOverride = atoi(line+21) ? 1 : 0;
        else if (!strncmp(line, "restore_override=", 17)) strncpy(g_restoreOverride, line+17, sizeof(g_restoreOverride)-1);
        line = strtok(NULL, "\n");
    }
}

/* Relay mode points Windows at itself, so the apps that follow the Windows
   proxy go through the relay too and nothing needs setting up twice. What was
   there before is kept, and put back when the relay stops. */
static void RelayTakeSystemProxy(int port)
{
    wchar_t server[512], over[512], addr[64];
    int en = 0;

    RegReadProxy(server, 512, &en);
    g_restoreEnable = en;
    g_restoreHasServer = RegReadStr(L"ProxyServer", server, sizeof(server) / sizeof(server[0]));
    g_restoreHasOverride = RegReadStr(L"ProxyOverride", over, sizeof(over) / sizeof(over[0]));
    g_restoreServer[0] = 0;
    g_restoreOverride[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, server, -1, g_restoreServer, sizeof(g_restoreServer), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, over, -1, g_restoreOverride, sizeof(g_restoreOverride), NULL, NULL);
    g_restoreValid = 1;

    _snwprintf(addr, 64, L"127.0.0.1:%d", port);
    g_proxyTakeFailed = 0;
    if (!RegWriteStr(L"ProxyServer", addr)) g_proxyTakeFailed = 1;
    if (!RegWriteDword(L"ProxyEnable", 1)) g_proxyTakeFailed = 1;
    RefreshWininet();
}

/* Puts the Windows proxy back exactly as it was before the relay took it. */
static void RelayRestoreSystemProxy(void)
{
    wchar_t w[1024];
    if (!g_restoreValid) return;

    if (g_restoreHasServer && g_restoreServer[0]) {
        MultiByteToWideChar(CP_UTF8, 0, g_restoreServer, -1, w, 1024);
        RegWriteStr(L"ProxyServer", w);
    } else {
        RegWriteStr(L"ProxyServer", NULL);
    }
    if (g_restoreHasOverride) {
        MultiByteToWideChar(CP_UTF8, 0, g_restoreOverride, -1, w, 1024);
        RegWriteStr(L"ProxyOverride", w);
    } else {
        RegWriteStr(L"ProxyOverride", NULL);
    }
    RegWriteDword(L"ProxyEnable", g_restoreEnable ? 1 : 0);
    RefreshWininet();

    g_restoreValid = 0;
    g_restoreEnable = 0;
    g_restoreHasServer = 0;
    g_restoreHasOverride = 0;
    g_restoreServer[0] = 0;
    g_restoreOverride[0] = 0;
    g_proxyTakeFailed = 0;
    SaveSettings();
}

/* ---------- state ---------- */

/* The two lines under the title of the status card, for whichever mode is
   selected, plus whether that mode is on. */
static void StatusStrings(wchar_t *title, wchar_t *detail, wchar_t *sub, int *on)
{
    wchar_t server[512];
    int en = 0, relay = RelayRunning();
    RegReadProxy(server, 512, &en);

    if (g_mode == MODE_RELAY) {
        *on = relay;
        if (relay) {
            char uh[256];
            int uport = 0;
            wcscpy(title, L"Relay is on");
            if (AppUpstream(uh, sizeof(uh), &uport, NULL)) {
                wchar_t wh[256];
                MultiByteToWideChar(CP_ACP, 0, uh, -1, wh, 256);
                _snwprintf(detail, 700, L"127.0.0.1:%d  ->  %s:%d", RelayListenPort(), wh, uport);
            } else {
                _snwprintf(detail, 700, L"127.0.0.1:%d  ->  no phone found yet", RelayListenPort());
            }
        } else {
            wcscpy(title, L"Relay is off");
            wcscpy(detail, L"Apps point at 127.0.0.1 and never change");
        }
        if (g_proxyTakeFailed) wcscpy(sub, L"Windows proxy: could not be set, set it by hand");
        else if (en && server[0]) _snwprintf(sub, 700, L"Windows proxy: on (%s)", server);
        else wcscpy(sub, L"Windows proxy: off");
    } else {
        *on = en;
        wcscpy(title, en ? L"Proxy is on" : L"Proxy is off");
        if (en && server[0]) _snwprintf(detail, 700, L"Address in use:   %s", server);
        else wcscpy(detail, L"Address in use:   none");
        if (relay) _snwprintf(sub, 700, L"Local relay: on (127.0.0.1:%d)", RelayListenPort());
        else wcscpy(sub, L"Local relay: off");
    }
}

static void UpdateUi(void)
{
    wchar_t title[128], detail[700], sub[700];
    int on = 0;
    int custom = (SendMessageW(hCombo, CB_GETCURSEL, 0, 0) == 1);

    StatusStrings(title, detail, sub, &on);
    EnableWindow(hServer, custom);
    if (g_mode == MODE_RELAY)
        SetWindowTextW(hPrimary, RelayRunning() ? L"Turn relay off" : L"Turn relay on");
    else
        SetWindowTextW(hPrimary, on ? L"Turn proxy off" : L"Turn proxy on");

    if (wcscmp(title, g_lastTitle) || wcscmp(detail, g_lastDetail) ||
        wcscmp(sub, g_lastSub) || on != g_lastOn) {
        wcscpy(g_lastTitle, title);
        wcscpy(g_lastDetail, detail);
        wcscpy(g_lastSub, sub);
        g_lastOn = on;
        InvalidateRect(g_hwnd, NULL, FALSE);
    }
}

static void CopyText(const wchar_t *text)
{
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    {
        size_t cb = (wcslen(text) + 1) * sizeof(wchar_t);
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, cb);
        if (g) {
            void *p = GlobalLock(g);
            if (p) { memcpy(p, text, cb); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); }
        }
    }
    CloseClipboard();
}

static void TestConnection(void)
{
    wchar_t server[512];
    int en = 0;
    RegReadProxy(server, 512, &en);

    if (g_mode == MODE_RELAY && !RelayRunning()) {
        MessageBoxW(g_hwnd, L"Turn the relay on first, then test.", APPNAME, MB_ICONINFORMATION);
        return;
    }

    wcscpy(g_testMsg, L"Testing...");
    InvalidateRect(g_hwnd, NULL, TRUE);
    UpdateWindow(g_hwnd);
    {
        HINTERNET hi, hu;
        int ok = 0;
        if (g_mode == MODE_RELAY) {
            wchar_t addr[64];
            _snwprintf(addr, 64, L"127.0.0.1:%d", RelayListenPort());
            hi = InternetOpenW(APPNAME, INTERNET_OPEN_TYPE_PROXY, addr, NULL, 0);
        } else if (en && server[0]) {
            hi = InternetOpenW(APPNAME, INTERNET_OPEN_TYPE_PROXY, server, NULL, 0);
        } else {
            hi = InternetOpenW(APPNAME, INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
        }
        if (hi) {
            DWORD to = 6000;
            InternetSetOptionW(hi, INTERNET_OPTION_CONNECT_TIMEOUT, &to, sizeof(to));
            hu = InternetOpenUrlW(hi, L"http://www.msftconnecttest.com/connecttest.txt", NULL, 0,
                                  INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_RELOAD, 0);
            if (hu) {
                char buf[64]; DWORD rd = 0;
                if (InternetReadFile(hu, buf, sizeof(buf)-1, &rd) && rd > 0) ok = 1;
                InternetCloseHandle(hu);
            }
            InternetCloseHandle(hi);
        }
        if (ok) wcscpy(g_testMsg, L"Connection OK");
        else wcscpy(g_testMsg, L"Connection failed");
    }
    InvalidateRect(g_hwnd, NULL, TRUE);
}

/* Turns the local relay on or off. */
static void ToggleRelay(void)
{
    wchar_t portw[16];
    int port;

    if (RelayRunning()) {
        RelayStop();
        RelayRestoreSystemProxy();
        KillTimer(g_hwnd, 1);
        g_testMsg[0] = 0;
        UpdateUi();
        return;
    }

    GetWindowTextW(hPort, portw, 16);
    port = _wtoi(portw);
    if (port < 1 || port > 65535) {
        MessageBoxW(g_hwnd, L"Port must be a number between 1 and 65535.", APPNAME, MB_ICONWARNING);
        return;
    }

    g_upPort = port;
    g_upCustom = (SendMessageW(hCombo, CB_GETCURSEL, 0, 0) == 1);
    if (g_upCustom) {
        wchar_t raw[128], clean[128];
        GetWindowTextW(hServer, raw, 128);
        CleanHost(raw, clean, 128);
        if (!clean[0]) {
            MessageBoxW(g_hwnd, L"Enter the phone's address, or switch the source back to the router gateway.", APPNAME, MB_ICONWARNING);
            return;
        }
        if (!wcscmp(clean, L"localhost") || !wcsncmp(clean, L"127.", 4)) {
            MessageBoxW(g_hwnd, L"The relay cannot point at 127.0.0.1: that is the address it listens on.\n\nEnter the phone's address, or switch the source to the router gateway.", APPNAME, MB_ICONWARNING);
            return;
        }
        WideCharToMultiByte(CP_ACP, 0, clean, -1, g_upHost, sizeof(g_upHost), NULL, NULL);
    } else {
        char gw[64];
        if (!GatewayCached(gw, sizeof(gw))) {
            MessageBoxW(g_hwnd, L"No default gateway was found on this connection, so the relay was not started.\n\nSwitch the source to Custom and enter the server address.", APPNAME, MB_ICONWARNING);
            return;
        }
    }

    if (!RelayStart(port, AppUpstream, NULL)) {
        wchar_t werr[400];
        MultiByteToWideChar(CP_UTF8, 0, RelayLastError(), -1, werr, 400);
        MessageBoxW(g_hwnd, werr[0] ? werr : L"The relay could not be started.", APPNAME, MB_ICONWARNING);
        return;
    }
    RelayTakeSystemProxy(port);
    SetTimer(g_hwnd, 1, 1000, NULL);
    SaveSettings();
    UpdateUi();
}

static void OnModeChange(void)
{
    int m = (int)SendMessageW(hMode, CB_GETCURSEL, 0, 0);
    if (m != MODE_RELAY) m = MODE_SYSTEM;
    if (m == g_mode) return;
    if (m == MODE_SYSTEM && RelayRunning()) {
        RelayStop();
        RelayRestoreSystemProxy();
        KillTimer(g_hwnd, 1);
        g_testMsg[0] = 0;
    }
    g_mode = m;
    SaveSettings();
    UpdateUi();
}

static void OnPrimary(void)
{
    wchar_t server[512]; int en = 0;

    if (g_mode == MODE_RELAY) { ToggleRelay(); return; }

    RegReadProxy(server, 512, &en);
    if (en) {
        RegWriteDword(L"ProxyEnable", 0);
        RegWriteStr(L"ProxyServer", NULL);
        RefreshWininet();
        UpdateUi();
        return;
    }
    wchar_t portw[16], bypass[512], hostw[128];
    GetWindowTextW(hPort, portw, 16);
    int port = _wtoi(portw);
    if (port < 1 || port > 65535) {
        MessageBoxW(g_hwnd, L"Port must be a number between 1 and 65535.", APPNAME, MB_ICONWARNING);
        return;
    }
    int custom = (SendMessageW(hCombo, CB_GETCURSEL, 0, 0) == 1);
    wchar_t addr[256];
    if (custom) {
        GetWindowTextW(hServer, hostw, 128);
        {
            wchar_t clean[128];
            CleanHost(hostw, clean, 128);
            wcscpy(hostw, clean);
        }
        if (!hostw[0]) {
            MessageBoxW(g_hwnd, L"Enter a server address, or switch the source back to the router gateway.", APPNAME, MB_ICONWARNING);
            return;
        }
        _snwprintf(addr, 256, L"%s:%d", hostw, port);
    } else {
        char gw[64];
        if (!GetGatewayV4(gw, 64)) {
            MessageBoxW(g_hwnd, L"No default gateway was found on this connection, so no proxy was set.\n\nSwitch the source to Custom and enter a server address.", APPNAME, MB_ICONWARNING);
            return;
        }
        _snwprintf(addr, 256, L"%hs:%d", gw, port);
        {
            wchar_t hostw2[64];
            MultiByteToWideChar(CP_ACP, 0, gw, -1, hostw2, 64);
            SetWindowTextW(hServer, hostw2);
        }
    }
    addr[255] = 0;
    RegWriteDword(L"ProxyEnable", 1);
    RegWriteStr(L"ProxyServer", addr);
    GetWindowTextW(hBypass, bypass, 512);
    RegWriteStr(L"ProxyOverride", bypass[0] ? bypass : NULL);
    RefreshWininet();
    SaveSettings();
    UpdateUi();
}

/* ---------- painting ---------- */

static void PaintWindow(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc0 = BeginPaint(h, &ps);
    RECT cr; GetClientRect(h, &cr);
    HDC dc = CreateCompatibleDC(dc0);
    HBITMAP bmp = CreateCompatibleBitmap(dc0, cr.right, cr.bottom);
    HGDIOBJ ob = SelectObject(dc, bmp);
    int R = cr.right;
    wchar_t title[128], detail[700], sub[700];
    int on = 0;

    HBRUSH bg = CreateSolidBrush(C_BG);
    FillRect(dc, &cr, bg); DeleteObject(bg);

    /* header */
    DrawIconEx(dc, S(24), S(20), g_icon, S(40), S(40), 0, NULL, DI_NORMAL);
    RECT r1 = { S(76), S(16), R - S(24), S(46) };
    DrawTextIn(dc, L"TetherVPN", r1, fH1, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT r2 = { S(77), S(46), R - S(24), S(68) };
    DrawTextIn(dc, L"System proxy or local relay", r2, fSmall, C_MUTED, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    /* status card */
    StatusStrings(title, detail, sub, &on);
    RECT card = { S(24), S(88), R - S(24), S(214) };
    FillRoundRect(dc, card, S(14), C_CARD, C_BORDER, 1);
    RECT rs = { S(44), S(104), R - S(140), S(140) };
    DrawTextIn(dc, title, rs, fH2, on ? C_ON : C_OFF, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT ra = { S(44), S(142), R - S(44), S(168) };
    DrawTextIn(dc, detail, ra, fSmall, C_MUTED, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT rb = { S(44), S(170), R - S(44), S(196) };
    DrawTextIn(dc, sub, rb, fTiny, C_MUTED, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT pill = { R - S(24) - S(84), S(108), R - S(24) - S(20), S(136) };
    FillRoundRect(dc, pill, S(14), on ? RGB(230,247,238) : RGB(253,236,236), on ? RGB(190,231,210) : RGB(246,205,205), 1);
    DrawTextIn(dc, on ? L"ON" : L"OFF", pill, fTiny, on ? C_ON : C_OFF, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    /* advanced card */
    RECT adv = { S(24), S(288), R - S(24), S(564) };
    FillRoundRect(dc, adv, S(14), C_CARD, C_BORDER, 1);
    RECT rah = { S(44), S(306), R - S(44), S(326) };
    DrawTextIn(dc, L"ADVANCED", rah, fTiny, C_MUTED, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT l0 = { S(44), S(338), S(150), S(360) };
    DrawTextIn(dc, L"Mode", l0, fSmall, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT f0 = { S(150), S(332), R - S(44), S(364) };
    FillRoundRect(dc, f0, S(8), C_FIELD, C_FIELDBRD, 1);

    RECT l1 = { S(44), S(376), S(150), S(398) };
    DrawTextIn(dc, L"Source", l1, fSmall, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT f1 = { S(150), S(370), R - S(44), S(402) };
    FillRoundRect(dc, f1, S(8), C_FIELD, C_FIELDBRD, 1);

    RECT l2 = { S(44), S(414), S(150), S(436) };
    DrawTextIn(dc, L"Server", l2, fSmall, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT f2 = { S(150), S(408), R - S(190), S(440) };
    FillRoundRect(dc, f2, S(8), C_FIELD, C_FIELDBRD, 1);
    RECT l3 = { R - S(180), S(414), R - S(120), S(436) };
    DrawTextIn(dc, L"Port", l3, fSmall, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT f3 = { R - S(112), S(408), R - S(44), S(440) };
    FillRoundRect(dc, f3, S(8), C_FIELD, C_FIELDBRD, 1);

    RECT l4 = { S(44), S(452), S(150), S(474) };
    DrawTextIn(dc, L"Bypass list", l4, fSmall, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT f4 = { S(150), S(446), R - S(44), S(478) };
    FillRoundRect(dc, f4, S(8), C_FIELD, C_FIELDBRD, 1);

    RECT hint = { S(150), S(482), R - S(44), S(502) };
    DrawTextIn(dc, L"Separate with semicolons. <local> skips local addresses.", hint, fTiny, C_MUTED, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    if (g_testMsg[0]) {
        RECT rt = { R - S(250), S(508), R - S(44), S(546) };
        COLORREF c = wcsstr(g_testMsg, L"OK") ? C_ON : (wcsstr(g_testMsg, L"Testing") ? C_MUTED : C_OFF);
        DrawTextIn(dc, g_testMsg, rt, fSmall, c, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    /* safety + footer */
    RECT sf = { S(24), S(580), R - S(24), S(624) };
    DrawTextIn(dc, L"Relay mode sends everything through the phone and puts your Windows proxy back when you turn it off. An app that ignores the system proxy can be pointed at 127.0.0.1 instead. If the internet stops working, press the button again.",
               sf, fTiny, C_MUTED, DT_LEFT | DT_TOP | DT_WORDBREAK);
    RECT foot = { S(24), S(630), R - S(280), S(654) };
    DrawTextIn(dc, L"Version " APPVERSION L"   ·   MIT license",
               foot, fTiny, RGB(152,162,176), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(dc0, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

/* owner drawn buttons */
static void PaintButton(LPDRAWITEMSTRUCT dis)
{
    int primary = (dis->CtlID == 101);
    int link = (dis->CtlID == 109 || dis->CtlID == 110);
    if (link) {
        int hov = (dis->CtlID == 109) ? g_hoverPrimary : g_hoverSecondary;
        wchar_t t[128]; GetWindowTextW(dis->hwndItem, t, 128);
        SetBkMode(dis->hDC, TRANSPARENT);
        HGDIOBJ of = SelectObject(dis->hDC, fTiny);
        SetTextColor(dis->hDC, hov ? C_ACCENT2 : C_ACCENT);
        DrawTextW(dis->hDC, t, -1, &dis->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dis->hDC, of);
        return;
    }
    int hov = primary ? g_hoverPrimary : g_hoverSecondary;
    RECT r = dis->rcItem;
    int rad = primary ? S(12) : S(9);
    COLORREF fill, txt, brd;
    if (primary) {
        fill = hov ? RGB(10,112,124) : C_ACCENT;
        txt = RGB(255,255,255); brd = fill;
    } else {
        fill = hov ? RGB(236,241,247) : C_CARD;
        txt = C_TEXT; brd = C_FIELDBRD;
    }
    if (dis->itemState & ODS_SELECTED) fill = primary ? RGB(8,96,106) : RGB(226,232,240);
    if (dis->itemState & ODS_DISABLED) { fill = RGB(226,231,238); txt = RGB(150,158,170); }
    FillRoundRect(dis->hDC, r, rad, fill, brd, 1);
    wchar_t t[128]; GetWindowTextW(dis->hwndItem, t, 128);
    DrawTextIn(dis->hDC, t, r, primary ? fBtn : fSmall, txt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

/* button subclass for hover */
static LRESULT CALLBACK BtnProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref)
{
    if (m == WM_MOUSEMOVE) {
        int *flag = (id == 101 || id == 109) ? &g_hoverPrimary : &g_hoverSecondary;
        if (!*flag) { *flag = 1; InvalidateRect(h, NULL, TRUE); }
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
    } else if (m == WM_MOUSELEAVE) {
        int *flag = (id == 101 || id == 109) ? &g_hoverPrimary : &g_hoverSecondary;
        *flag = 0; InvalidateRect(h, NULL, TRUE);
    }
    return DefSubclassProc(h, m, w, l);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        HDC dc = GetDC(h);
        InitializeCriticalSection(&g_gwLock);
        g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(h, dc);
        fH1   = CreateFontW(PT(19), 0,0,0, FW_SEMIBOLD, 0,0,0, DEFAULT_CHARSET, 0,0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        fH2   = CreateFontW(PT(17), 0,0,0, FW_SEMIBOLD, 0,0,0, DEFAULT_CHARSET, 0,0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        fSmall= CreateFontW(PT(10), 0,0,0, FW_NORMAL,   0,0,0, DEFAULT_CHARSET, 0,0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        fTiny = CreateFontW(PT(8),  0,0,0, FW_NORMAL,   0,0,0, DEFAULT_CHARSET, 0,0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        fBtn  = CreateFontW(PT(11), 0,0,0, FW_SEMIBOLD, 0,0,0, DEFAULT_CHARSET, 0,0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

        g_icon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(101), IMAGE_ICON, S(32), S(32), LR_DEFAULTCOLOR);
        if (!g_icon) g_icon = LoadIconW(NULL, IDI_APPLICATION);
        SendMessageW(h, WM_SETICON, ICON_BIG, (LPARAM)LoadImageW(g_inst, MAKEINTRESOURCEW(101), IMAGE_ICON, S(32), S(32), LR_DEFAULTCOLOR));
        SendMessageW(h, WM_SETICON, ICON_SMALL, (LPARAM)LoadImageW(g_inst, MAKEINTRESOURCEW(101), IMAGE_ICON, S(16), S(16), LR_DEFAULTCOLOR));

        hPrimary = CreateWindowExW(0, L"BUTTON", L"Turn proxy on", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   S(24), S(226), S(472), S(48), h, (HMENU)101, NULL, NULL);
        hSecondary = CreateWindowExW(0, L"BUTTON", L"Test connection", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   S(44), S(508), S(170), S(38), h, (HMENU)103, NULL, NULL);
        hCopy = CreateWindowExW(0, L"BUTTON", L"Copy address", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   S(222), S(508), S(120), S(38), h, (HMENU)108, NULL, NULL);
        hTg = CreateWindowExW(0, L"BUTTON", L"Contact the developer", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   S(250), S(630), S(180), S(24), h, (HMENU)109, NULL, NULL);
        hAbout = CreateWindowExW(0, L"BUTTON", L"About", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   S(446), S(630), S(50), S(24), h, (HMENU)110, NULL, NULL);
        hMode = CreateWindowExW(0, L"COMBOBOX", NULL, WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                S(154), S(332), S(272), S(200), h, (HMENU)111, NULL, NULL);
        SendMessageW(hMode, CB_ADDSTRING, 0, (LPARAM)L"System proxy");
        SendMessageW(hMode, CB_ADDSTRING, 0, (LPARAM)L"Local relay");
        SendMessageW(hMode, CB_SETCURSEL, 0, 0);
        hCombo = CreateWindowExW(0, L"COMBOBOX", NULL, WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                 S(154), S(370), S(272), S(200), h, (HMENU)104, NULL, NULL);
        SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"Router gateway");
        SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"Custom server");
        SendMessageW(hCombo, CB_SETCURSEL, 0, 0);
        hServer = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                  S(158), S(410), S(160), S(24), h, (HMENU)105, NULL, NULL);
        hPort = CreateWindowExW(0, L"EDIT", L"8080", WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_AUTOHSCROLL,
                                S(372), S(410), S(60), S(24), h, (HMENU)106, NULL, NULL);
        hBypass = CreateWindowExW(0, L"EDIT", L"<local>", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                  S(158), S(448), S(274), S(24), h, (HMENU)107, NULL, NULL);
        SendMessageW(hPrimary, WM_SETFONT, (WPARAM)fBtn, TRUE);
        SendMessageW(hSecondary, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SendMessageW(hCopy, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SendMessageW(hTg, WM_SETFONT, (WPARAM)fTiny, TRUE);
        SendMessageW(hAbout, WM_SETFONT, (WPARAM)fTiny, TRUE);
        SendMessageW(hMode, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SendMessageW(hCombo, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SendMessageW(hServer, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SendMessageW(hPort, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SendMessageW(hBypass, WM_SETFONT, (WPARAM)fSmall, TRUE);
        SetWindowSubclass(hPrimary, BtnProc, 101, 0);
        SetWindowSubclass(hSecondary, BtnProc, 103, 0);
        SetWindowSubclass(hCopy, BtnProc, 108, 0);
        SetWindowSubclass(hTg, BtnProc, 109, 0);
        SetWindowSubclass(hAbout, BtnProc, 110, 0);
        LoadSettings();
        if (g_restoreValid) RelayRestoreSystemProxy();
        {
            wchar_t raw[128], clean[128];
            GetWindowTextW(hServer, raw, 128);
            CleanHost(raw, clean, 128);
            if (wcscmp(raw, clean)) SetWindowTextW(hServer, clean);
        }
        UpdateUi();
        return 0;
    }
    case WM_SIZE: {
        RECT cr; GetClientRect(h, &cr);
        int R = cr.right;
        MoveWindow(hPrimary, S(24), S(226), R - S(48), S(48), TRUE);
        MoveWindow(hSecondary, S(44), S(508), S(170), S(38), TRUE);
        MoveWindow(hCopy, S(222), S(508), S(120), S(38), TRUE);
        MoveWindow(hTg, R - S(270), S(630), S(180), S(24), TRUE);
        MoveWindow(hAbout, R - S(84), S(630), S(50), S(24), TRUE);
        MoveWindow(hMode, S(154), S(332), R - S(44) - S(154) - S(8), S(200), TRUE);
        MoveWindow(hCombo, S(154), S(370), R - S(44) - S(154) - S(8), S(200), TRUE);
        MoveWindow(hServer, S(158), S(410), R - S(190) - S(158) - S(8), S(24), TRUE);
        MoveWindow(hPort, R - S(108), S(410), S(58), S(24), TRUE);
        MoveWindow(hBypass, S(158), S(448), R - S(44) - S(158) - S(8), S(24), TRUE);
        return 0;
    }
    case WM_TIMER:
        if (w == 1) { UpdateUi(); return 0; }
        break;
    case WM_PAINT: PaintWindow(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetBkColor(dc, C_FIELD);
        SetTextColor(dc, C_TEXT);
        static HBRUSH fb;
        if (!fb) fb = CreateSolidBrush(C_FIELD);
        return (LRESULT)fb;
    }
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)w;
        SetBkColor(dc, C_CARD); SetTextColor(dc, C_TEXT);
        static HBRUSH lb;
        if (!lb) lb = CreateSolidBrush(C_CARD);
        return (LRESULT)lb;
    }
    case WM_DRAWITEM: PaintButton((LPDRAWITEMSTRUCT)l); return TRUE;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case 101: OnPrimary(); return 0;
        case 103: TestConnection(); return 0;
        case 108: {
            if (g_mode == MODE_RELAY) {
                if (RelayRunning()) {
                    wchar_t a[64];
                    _snwprintf(a, 64, L"127.0.0.1:%d", RelayListenPort());
                    CopyText(a);
                    wcscpy(g_testMsg, L"Address copied");
                    InvalidateRect(h, NULL, TRUE);
                } else {
                    MessageBoxW(h, L"The relay is off, so there is no address to copy.", APPNAME, MB_ICONINFORMATION);
                }
                return 0;
            }
            {
                wchar_t server[512]; int en = 0;
                RegReadProxy(server, 512, &en);
                if (en && server[0]) {
                    CopyText(server);
                    wcscpy(g_testMsg, L"Address copied");
                    InvalidateRect(h, NULL, TRUE);
                } else {
                    MessageBoxW(h, L"The proxy is off, so there is no address to copy.", APPNAME, MB_ICONINFORMATION);
                }
            }
            return 0;
        }
        case 109: ShellExecuteW(h, L"open", TELEGRAM_URL, NULL, NULL, SW_SHOWNORMAL); return 0;
        case 110: {
            wchar_t msg[900];
            _snwprintf(msg, 900,
                L"%s %s\n\nTwo ways to reach your phone's proxy:\n\nSystem proxy turns the Windows proxy on and off in one click.\n\nLocal relay runs a small proxy on 127.0.0.1 and points Windows at it, so everything goes through the phone at one address that never changes. An app that keeps its own proxy setting can be pointed at 127.0.0.1 instead.\n\nUse the Contact the developer button at the bottom of the window to reach the author.\n\nMIT license. Source code included with the program.",
                APPNAME, APPVERSION);
            MessageBoxW(h, msg, L"About " APPNAME, MB_ICONINFORMATION);
            return 0;
        }
        case 104: if (HIWORD(w) == CBN_SELCHANGE) UpdateUi(); return 0;
        case 111: if (HIWORD(w) == CBN_SELCHANGE) OnModeChange(); return 0;
        }
        break;
    case WM_DESTROY:
        KillTimer(h, 1);
        RelayStop();
        RelayRestoreSystemProxy();
        SaveSettings();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    g_inst = inst;
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = L"TetherVPNWnd";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(101));
    RegisterClassW(&wc);
    RECT wr = { 0, 0, 520, 670 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int W = wr.right - wr.left, H = wr.bottom - wr.top;
    int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    g_hwnd = CreateWindowExW(0, L"TetherVPNWnd", L"TetherVPN", style,
        (sx - W)/2, (sy - H)/2, W, H, NULL, NULL, inst, NULL);
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
