/* relay.c -- local HTTP/HTTPS relay for TetherVPN.
 *
 * One listener on 127.0.0.1, one thread per client connection. Plain HTTP is
 * forwarded to the upstream proxy with the absolute request URI kept, HTTPS
 * arrives as CONNECT and is tunnelled through the upstream proxy byte for
 * byte. Everything is streamed in both directions; no body is ever buffered
 * whole. The upstream address is looked up again for every new connection, so
 * a phone that comes back with a different address is picked up without
 * restarting the app.
 *
 * This file is plain C with a small socket shim at the top: it builds as part
 * of the Windows program and also on Linux, which is how relay_selftest.c
 * exercises it.
 */
#include "relay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>
typedef SOCKET rsock;
#define RS_BAD      INVALID_SOCKET
#define rs_close    closesocket
static int rs_net_init(void) { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }
static void rs_net_done(void) { WSACleanup(); }
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
typedef int rsock;
#define RS_BAD      (-1)
#define rs_close    close
static int rs_net_init(void) { return 1; }
static void rs_net_done(void) {}
#endif

#define HDR_CAP      (16 * 1024)   /* largest request/response header block we accept */
#define HDR_MS       20000         /* time allowed to receive a header block */
#define CONNECT_MS    6000         /* time allowed to reach the upstream proxy */
#define IO_MS        30000         /* socket send/receive timeout */
#define IDLE_MS     120000         /* close a tunnel that has been silent this long */
#define MAX_CONN     200           /* simultaneous client connections */
#define BUF_SZ      (16 * 1024)

#ifdef _WIN32
#define ATOMIC_INC(v) InterlockedIncrement((volatile LONG *)&(v))
#define ATOMIC_DEC(v) InterlockedDecrement((volatile LONG *)&(v))
#else
#define ATOMIC_INC(v) __sync_add_and_fetch(&(v), 1)
#define ATOMIC_DEC(v) __sync_sub_and_fetch(&(v), 1)
#endif

static rsock            g_listen = RS_BAD;
static volatile int     g_stop = 0;
static volatile int     g_running = 0;
static volatile long    g_active = 0;
static volatile long    g_total = 0;
static int              g_port = 0;
static RelayUpstreamFn  g_upstream = NULL;
static void            *g_ud = NULL;
static char             g_err[200] = {0};

#ifdef _WIN32
static HANDLE g_accept_thread = NULL;
#else
static pthread_t g_accept_thread;
#endif

/* ---------- small helpers ---------- */

static long now_ms(void)
{
#ifdef _WIN32
    return (long)GetTickCount();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)(ts.tv_sec * 1000L + ts.tv_nsec / 1000000L);
#endif
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static void set_err(const char *msg)
{
    size_t i;
    for (i = 0; msg[i] && i + 1 < sizeof(g_err); i++) g_err[i] = msg[i];
    g_err[i] = 0;
}

static int ci_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        char a = *s, b = *prefix;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
        s++; prefix++;
    }
    return 1;
}

static int ci_word(const char *s, int len, const char *word)
{
    int i;
    for (i = 0; i < len; i++) {
        char a = s[i], b = word[i];
        if (!b) return 0;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return 0;
    }
    return word[len] == 0;
}

/* Case-insensitive search for word inside s[0..len). */
static int ci_contains(const char *s, int len, const char *word)
{
    int wl = (int)strlen(word), i;
    for (i = 0; i + wl <= len; i++)
        if (ci_word(s + i, wl, word)) return 1;
    return 0;
}

/* Sends everything or reports failure. Blocking sockets with a send timeout
   mean this cannot hang forever. */
static int SendAll(rsock s, const char *p, int n)
{
    int off = 0;
    while (off < n) {
        int r = send(s, p + off, n - off, 0);
        if (r <= 0) {
#ifndef _WIN32
            if (r < 0 && errno == EINTR) continue;
#endif
            return 0;
        }
        off += r;
    }
    return 1;
}

/* Reads until the header block ends (\r\n\r\n or \n\n) or the deadline passes.
   Any bytes belonging to the body or tunnel stay in buf, after the header. */
static int RecvHeader(rsock s, char *buf, int cap, int *out_len, int ms)
{
    int got = 0;
    long start = now_ms();
    buf[0] = 0;
    while (got < cap - 1) {
        int r;
        if (now_ms() - start > ms) return 0;
        r = recv(s, buf + got, cap - 1 - got, 0);
        if (r <= 0) {
#ifndef _WIN32
            if (r < 0 && errno == EINTR) continue;
#endif
            return 0;
        }
        got += r;
        buf[got] = 0;
        if (strstr(buf, "\r\n\r\n") || strstr(buf, "\n\n")) { *out_len = got; return 1; }
    }
    return 0;
}

/* Index just past the end of the header block, or len when it never ended. */
static int HeaderEnd(const char *buf, int len)
{
    const char *p = strstr(buf, "\r\n\r\n");
    if (p) return (int)(p - buf) + 4;
    p = strstr(buf, "\n\n");
    if (p) return (int)(p - buf) + 2;
    return len;
}

static int StatusCode(const char *resp)
{
    const char *p = strchr(resp, ' ');
    if (!p) return 0;
    return atoi(p + 1);
}

/* Value of a header line, scanning from the first header line to the end of
   the block. Returns 1 when found. */
static int HeaderValue(const char *block, int block_len, const char *name,
                       char *out, int cch)
{
    const char *p = block;
    const char *end = block + block_len;
    size_t nlen = strlen(name);
    out[0] = 0;
    while (p < end) {
        const char *nl = p;
        while (nl < end && *nl != '\n') nl++;
        if ((size_t)(nl - p) > nlen && ci_prefix(p, name) && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            int i = 0;
            while (v < nl && (*v == ' ' || *v == '\t')) v++;
            while (v < nl && *v != '\r' && *v != '\n' && i + 1 < cch) out[i++] = *v++;
            out[i] = 0;
            return i > 0;
        }
        p = nl + 1;
    }
    return 0;
}

static rsock ConnectUpstream(const char *host, int port, int ms)
{
    struct addrinfo hints, *res = NULL, *ai;
    char portstr[16];
    rsock s = RS_BAD;

    snprintf(portstr, sizeof(portstr), "%d", port);
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (getaddrinfo(host, portstr, &hints, &res) != 0) return RS_BAD;

    for (ai = res; ai; ai = ai->ai_next) {
        int rc;
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == RS_BAD) continue;
        /* non-blocking connect so a dead phone cannot stall the thread */
#ifdef _WIN32
        {
            u_long nb = 1;
            ioctlsocket(s, FIONBIO, &nb);
        }
#else
        {
            int fl = fcntl(s, F_GETFL, 0);
            fcntl(s, F_SETFL, fl | O_NONBLOCK);
        }
#endif
        rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc != 0) {
            fd_set ws, es;
            struct timeval tv;
            int ready, soerr = 0;
#ifdef _WIN32
            int slen = (int)sizeof(soerr);
#else
            socklen_t slen = (socklen_t)sizeof(soerr);
#endif
            FD_ZERO(&ws); FD_ZERO(&es);
            FD_SET(s, &ws); FD_SET(s, &es);
            tv.tv_sec = ms / 1000;
            tv.tv_usec = (ms % 1000) * 1000;
            ready = select((int)s + 1, NULL, &ws, &es, &tv);
            if (ready <= 0 || !FD_ISSET(s, &ws)) { rs_close(s); s = RS_BAD; continue; }
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
            if (soerr) { rs_close(s); s = RS_BAD; continue; }
        }
        /* back to blocking, with timeouts, for the streaming phase */
#ifdef _WIN32
        {
            u_long nb = 0;
            ioctlsocket(s, FIONBIO, &nb);
            {
                DWORD to = IO_MS;
                setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof(to));
                setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof(to));
            }
        }
#else
        {
            int fl = fcntl(s, F_GETFL, 0);
            fcntl(s, F_SETFL, fl & ~O_NONBLOCK);
            {
                struct timeval to;
                to.tv_sec = IO_MS / 1000;
                to.tv_usec = 0;
                setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));
                setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
            }
        }
#endif
        {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
        }
        break;
    }
    freeaddrinfo(res);
    return s;
}

/* Copies bytes both ways until either side finishes, the connection breaks or
   the relay is asked to stop. */
static void Pump(rsock a, rsock b)
{
    char *buf = (char *)malloc(BUF_SZ);
    int a_open = 1, b_open = 1;
    long idle = 0;
    if (!buf) return;
    while ((a_open || b_open) && !g_stop) {
        fd_set rs;
        struct timeval tv;
        int ready;
        FD_ZERO(&rs);
        if (a_open) FD_SET(a, &rs);
        if (b_open) FD_SET(b, &rs);
        tv.tv_sec = 0;
        tv.tv_usec = 250 * 1000;
        ready = select((int)((a > b ? a : b) + 1), &rs, NULL, NULL, &tv);
        if (ready < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (ready == 0) {
            idle += 250;
            if (idle >= IDLE_MS) break;
            continue;
        }
        if (a_open && FD_ISSET(a, &rs)) {
            int r = recv(a, buf, BUF_SZ, 0);
            if (r <= 0) { a_open = 0; shutdown(b, 1 /* SD_SEND */); }
            else if (!SendAll(b, buf, r)) break;
            else idle = 0;
        }
        if (b_open && FD_ISSET(b, &rs)) {
            int r = recv(b, buf, BUF_SZ, 0);
            if (r <= 0) { b_open = 0; shutdown(a, 1 /* SD_SEND */); }
            else if (!SendAll(a, buf, r)) break;
            else idle = 0;
        }
    }
    free(buf);
}

static void SendError(rsock c, int code, const char *why)
{
    char body[300], head[400];
    int bl, hl;
    snprintf(body, sizeof(body), "TetherVPN relay: %s\n", why);
    bl = (int)strlen(body);
    hl = snprintf(head, sizeof(head),
                  "HTTP/1.1 %d %s\r\n"
                  "Content-Type: text/plain; charset=utf-8\r\n"
                  "Content-Length: %d\r\n"
                  "Connection: close\r\n\r\n",
                  code, code == 502 ? "Bad Gateway" : "Bad Request", bl);
    if (hl > 0 && hl < (int)sizeof(head)) SendAll(c, head, hl);
    SendAll(c, body, bl);
}

/* ---------- one client connection ---------- */

typedef struct { rsock c; } Conn;

static void ConnRun(Conn *cx)
{
    rsock c = cx->c, up = RS_BAD;
    char *in = NULL, *out = NULL, *rsp = NULL;
    int in_len = 0, hdr_end = 0, extra = 0;
    char method[16], target[1024], uh[256];
    char *line_end, *sp1, *sp2;
    int mlen, tlen, uport = 0, upgrade = 0;
    char *p;
    int o = 0;
    size_t need;

    free(cx);

    in = (char *)malloc(HDR_CAP);
    if (!in) goto done;

    if (!RecvHeader(c, in, HDR_CAP, &in_len, HDR_MS)) goto done;

    line_end = strchr(in, '\n');
    if (!line_end) goto done;
    sp1 = (char *)memchr(in, ' ', (size_t)(line_end - in));
    if (!sp1) goto done;
    sp2 = (char *)memchr(sp1 + 1, ' ', (size_t)(line_end - (sp1 + 1)));
    if (!sp2) goto done;
    mlen = (int)(sp1 - in);
    tlen = (int)(sp2 - sp1 - 1);
    if (mlen <= 0 || mlen >= (int)sizeof(method)) goto done;
    if (tlen <= 0 || tlen >= (int)sizeof(target)) goto done;
    memcpy(method, in, (size_t)mlen); method[mlen] = 0;
    memcpy(target, sp1 + 1, (size_t)tlen); target[tlen] = 0;
    hdr_end = HeaderEnd(in, in_len);
    extra = in_len - hdr_end;

    if (!g_upstream || !g_upstream(uh, sizeof(uh), &uport, g_ud)) {
        SendError(c, 502, "no upstream proxy is known right now");
        goto done;
    }
    up = ConnectUpstream(uh, uport, CONNECT_MS);
    if (up == RS_BAD) {
        SendError(c, 502, "the upstream proxy did not accept a connection");
        goto done;
    }

    if (ci_word(method, mlen, "connect")) {
        /* HTTPS: ask the upstream proxy for a tunnel, then just pipe bytes */
        char req[1200];
        int rlen = 0, n;
        rsp = (char *)malloc(HDR_CAP);
        if (!rsp) goto done;
        n = snprintf(req, sizeof(req), "CONNECT %s HTTP/1.1\r\nHost: %s\r\n\r\n", target, target);
        if (n <= 0 || n >= (int)sizeof(req)) goto done;
        if (!SendAll(up, req, n)) {
            SendError(c, 502, "the upstream proxy closed the connection");
            goto done;
        }
        if (!RecvHeader(up, rsp, HDR_CAP, &rlen, HDR_MS)) {
            SendError(c, 502, "the upstream proxy did not answer the tunnel request");
            goto done;
        }
        if (!SendAll(c, rsp, rlen)) goto done;
        if (StatusCode(rsp) >= 200 && StatusCode(rsp) < 300) Pump(c, up);
        goto done;
    }

    /* Plain HTTP: forward the request with the absolute URI, one request per
       upstream connection, and stream the answer back untouched. */
    {
        char uri[2048];
        if (strstr(target, "://")) {
            snprintf(uri, sizeof(uri), "%s", target);
        } else {
            char hosth[256];
            if (!HeaderValue(in + (line_end - in) + 1, hdr_end - (int)(line_end - in) - 1,
                             "Host", hosth, (int)sizeof(hosth)) || !hosth[0]) {
                SendError(c, 400, "the request has no Host header");
                goto done;
            }
            snprintf(uri, sizeof(uri), "http://%s%s", hosth, target);
        }

        need = strlen(method) + strlen(uri) + (size_t)in_len + 512;
        out = (char *)malloc(need);
        if (!out) goto done;
        o = snprintf(out, need, "%s %s HTTP/1.1\r\n", method, uri);
        p = line_end + 1;
        while (p < in + hdr_end) {
            char *nl = strchr(p, '\n');
            int l, skip = 0;
            if (!nl || nl >= in + hdr_end) break;
            l = (int)(nl - p);
            if (l > 0 && p[l - 1] == '\r') l--;   /* the CR is added back below */
            if (l <= 0) break;                    /* blank line ends the block */
            if (ci_prefix(p, "Proxy-Connection:")) skip = 1;
            else if (ci_prefix(p, "Connection:")) {
                skip = 1;
                if (ci_contains(p, l, "upgrade")) upgrade = 1;
            } else if (ci_prefix(p, "Keep-Alive:")) skip = 1;
            if (!skip && o + l + 3 < (int)need) {
                memcpy(out + o, p, (size_t)l);
                o += l;
                out[o++] = '\r';
                out[o++] = '\n';
            }
            p = nl + 1;
        }
        if (upgrade) {
            memcpy(out + o, "Connection: Upgrade\r\n", 21);
            o += 21;
        } else {
            memcpy(out + o, "Connection: close\r\n", 19);
            o += 19;
        }
        out[o++] = '\r';
        out[o++] = '\n';

        if (!SendAll(up, out, o) || (extra > 0 && !SendAll(up, in + hdr_end, extra))) {
            SendError(c, 502, "the upstream proxy closed the connection");
            goto done;
        }
        Pump(c, up);
    }

done:
    if (up != RS_BAD) rs_close(up);
    rs_close(c);
    free(in);
    free(rsp);
    free(out);
    ATOMIC_DEC(g_active);
}

#ifdef _WIN32
static unsigned __stdcall conn_thread(void *p) { ConnRun((Conn *)p); return 0; }
static int spawn_conn(Conn *cx)
{
    uintptr_t h = _beginthreadex(NULL, 0, conn_thread, cx, 0, NULL);
    if (!h) return 0;
    CloseHandle((HANDLE)h);
    return 1;
}
#else
static void *conn_thread(void *p) { ConnRun((Conn *)p); return NULL; }
static int spawn_conn(Conn *cx)
{
    pthread_t t;
    pthread_attr_t a;
    int rc;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&t, &a, conn_thread, cx);
    pthread_attr_destroy(&a);
    return rc == 0;
}
#endif

/* ---------- listener ---------- */

static void AcceptLoop(void)
{
    while (!g_stop) {
        fd_set rs;
        struct timeval tv;
        int ready;
        rsock c;
        Conn *cx;

        if (g_listen == RS_BAD) break;
        FD_ZERO(&rs);
        FD_SET(g_listen, &rs);
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;
        ready = select((int)g_listen + 1, &rs, NULL, NULL, &tv);
        if (ready < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (ready == 0) continue;

        c = accept(g_listen, NULL, NULL);
        if (c == RS_BAD) {
            if (g_stop) break;
            sleep_ms(10);
            continue;
        }
        if (g_stop) { rs_close(c); break; }
        if (g_active >= MAX_CONN) { rs_close(c); continue; }

        cx = (Conn *)malloc(sizeof(Conn));
        if (!cx) { rs_close(c); continue; }
        cx->c = c;
        ATOMIC_INC(g_active);
        ATOMIC_INC(g_total);
        if (!spawn_conn(cx)) {
            ATOMIC_DEC(g_active);
            rs_close(c);
            free(cx);
        }
    }
    if (g_listen != RS_BAD) { rs_close(g_listen); g_listen = RS_BAD; }
}

#ifdef _WIN32
static unsigned __stdcall accept_thread(void *p) { (void)p; AcceptLoop(); return 0; }
#else
static void *accept_thread(void *p) { (void)p; AcceptLoop(); return NULL; }
#endif

/* Something already listening on the loopback port? */
static int PortInUse(int port)
{
    struct sockaddr_in a;
    rsock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int busy = 0;
    if (s == RS_BAD) return 0;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef _WIN32
    {
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
    }
#else
    {
        int fl = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, fl | O_NONBLOCK);
    }
#endif
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
        busy = 1;
    } else {
        fd_set ws;
        struct timeval tv;
        FD_ZERO(&ws);
        FD_SET(s, &ws);
        tv.tv_sec = 0;
        tv.tv_usec = 300 * 1000;
        if (select((int)s + 1, NULL, &ws, NULL, &tv) > 0 && FD_ISSET(s, &ws)) {
            int soerr = 0;
#ifdef _WIN32
            int slen = (int)sizeof(soerr);
#else
            socklen_t slen = (socklen_t)sizeof(soerr);
#endif
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
            busy = (soerr == 0);
        }
    }
    rs_close(s);
    return busy;
}

int RelayStart(int listen_port, RelayUpstreamFn upstream, void *ud)
{
    rsock s;
    struct sockaddr_in a;

    if (g_running) return 1;
    g_err[0] = 0;

    if (listen_port < 1 || listen_port > 65535) {
        set_err("That port number is not valid.");
        return 0;
    }
    if (!rs_net_init()) {
        set_err("Windows networking (Winsock) could not be started.");
        return 0;
    }

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == RS_BAD) {
        set_err("A socket could not be opened.");
        rs_net_done();
        return 0;
    }
    {
        int one = 1;
        /* SO_REUSEADDR, not SO_EXCLUSIVEADDRUSE: the relay has to be able to
           come back on the same port straight after being switched off, while
           connections from the last session are still winding down. */
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    }
    if (PortInUse(listen_port)) {
        char msg[120];
        rs_close(s);
        snprintf(msg, sizeof(msg),
                 "Port %d is already in use on this PC. Close whatever owns it, or pick another port.",
                 listen_port);
        set_err(msg);
        rs_net_done();
        return 0;
    }
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)listen_port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   /* 127.0.0.1 only */

    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        char msg[120];
        rs_close(s);
        snprintf(msg, sizeof(msg),
                 "Port %d is already in use on this PC. Close whatever owns it, or pick another port.",
                 listen_port);
        set_err(msg);
        rs_net_done();
        return 0;
    }
    if (listen(s, SOMAXCONN) != 0) {
        rs_close(s);
        set_err("The relay could not start listening on that port.");
        rs_net_done();
        return 0;
    }

    g_listen = s;
    g_port = listen_port;
    g_upstream = upstream;
    g_ud = ud;
    g_stop = 0;
    g_running = 1;

#ifdef _WIN32
    {
        uintptr_t h = _beginthreadex(NULL, 0, accept_thread, NULL, 0, NULL);
        if (!h) {
            g_running = 0;
            rs_close(g_listen);
            g_listen = RS_BAD;
            rs_net_done();
            set_err("The relay thread could not be created.");
            return 0;
        }
        g_accept_thread = (HANDLE)h;
    }
#else
    if (pthread_create(&g_accept_thread, NULL, accept_thread, NULL) != 0) {
        g_running = 0;
        rs_close(g_listen);
        g_listen = RS_BAD;
        set_err("The relay thread could not be created.");
        return 0;
    }
#endif
    return 1;
}

void RelayStop(void)
{
    int i;

    if (!g_running) return;
    g_stop = 1;
    g_running = 0;

#ifdef _WIN32
    if (g_accept_thread) {
        WaitForSingleObject(g_accept_thread, 5000);
        CloseHandle(g_accept_thread);
        g_accept_thread = NULL;
    }
#else
    pthread_join(g_accept_thread, NULL);
#endif
    /* the accept thread closed the listener; give live connections a moment */
    for (i = 0; i < 40 && g_active > 0; i++) sleep_ms(50);

    g_upstream = NULL;
    g_ud = NULL;
    g_port = 0;
    if (g_active == 0) rs_net_done();   /* else the last connections release it */
}

int RelayRunning(void) { return g_running; }
int RelayListenPort(void) { return g_port; }
long RelayTotalConnections(void) { return g_total; }
const char *RelayLastError(void) { return g_err; }
