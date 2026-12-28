/* relay_selftest.c -- drives relay.c without the GUI, for relay_selftest.py.
 *
 *   relay_test <listen-port> <upstream-host> <upstream-port>
 *
 * Prints "READY <port>" once the listener is up, then reads one command per
 * line from stdin:
 *
 *   host <host> <port>   change the upstream the relay resolves next
 *   noup                 make the upstream lookup fail (no phone on the network)
 *   up                   let the lookup succeed again
 *   stop                 stop the relay, print "STOPPED"
 *   start <port>         start the relay again on that port
 *   quit                 stop and exit
 */
#include "relay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_host[128] = "127.0.0.1";
static int  g_port = 0;
static int  g_fail = 0;

static int lookup(char *host, size_t cch, int *port, void *ud)
{
    (void)ud;
    if (g_fail || !g_host[0]) return 0;
    snprintf(host, cch, "%s", g_host);
    *port = g_port;
    return 1;
}

int main(int argc, char **argv)
{
    int listen_port;
    char line[256];

    if (argc < 4) {
        fprintf(stderr, "usage: %s <listen-port> <upstream-host> <upstream-port>\n", argv[0]);
        return 2;
    }
    listen_port = atoi(argv[1]);
    snprintf(g_host, sizeof(g_host), "%s", argv[2]);
    g_port = atoi(argv[3]);

    if (!RelayStart(listen_port, lookup, NULL)) {
        printf("FAIL %s\n", RelayLastError());
        fflush(stdout);
        return 1;
    }
    printf("READY %d\n", RelayListenPort());
    fflush(stdout);

    while (fgets(line, sizeof(line), stdin)) {
        if (!strncmp(line, "host ", 5)) {
            char h[128];
            int p = 0;
            if (sscanf(line + 5, "%127s %d", h, &p) == 2) {
                snprintf(g_host, sizeof(g_host), "%s", h);
                g_port = p;
                printf("OK host\n");
            } else {
                printf("ERR host\n");
            }
        } else if (!strncmp(line, "noup", 4)) {
            g_fail = 1;
            printf("OK noup\n");
        } else if (!strncmp(line, "up", 2)) {
            g_fail = 0;
            printf("OK up\n");
        } else if (!strncmp(line, "stop", 4)) {
            RelayStop();
            printf("STOPPED running=%d\n", RelayRunning());
        } else if (!strncmp(line, "start ", 6)) {
            int p = atoi(line + 6);
            if (RelayStart(p, lookup, NULL)) printf("READY %d\n", RelayListenPort());
            else printf("FAIL %s\n", RelayLastError());
        } else if (!strncmp(line, "quit", 4)) {
            break;
        }
        fflush(stdout);
    }

    RelayStop();
    printf("EXIT running=%d\n", RelayRunning());
    fflush(stdout);
    return 0;
}
