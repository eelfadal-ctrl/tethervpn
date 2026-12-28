/* relay.h -- local HTTP/HTTPS relay for TetherVPN.
 *
 * The relay listens on 127.0.0.1 only, so apps that keep their own proxy
 * settings (Telegram Desktop, Firefox) can be pointed at one fixed address
 * instead of at the phone's address, which changes.
 */
#ifndef TETHER_RELAY_H
#define TETHER_RELAY_H

#include <stddef.h>

/* Called for every new client connection to find the upstream proxy.
   Fills host (and port) and returns 1, or returns 0 when no upstream is
   known right now; the relay then answers the client with 502. */
typedef int (*RelayUpstreamFn)(char *host, size_t cch, int *port, void *ud);

/* Starts listening on 127.0.0.1:listen_port. Returns 1 on success. On failure
   returns 0 and RelayLastError() says why, in plain words. */
int RelayStart(int listen_port, RelayUpstreamFn upstream, void *ud);

/* Stops the listener, closes every connection and returns once the port is
   free again. Safe to call when the relay is not running. */
void RelayStop(void);

int RelayRunning(void);
int RelayListenPort(void);
long RelayTotalConnections(void);

/* Last start failure, UTF-8, empty when the last start worked. */
const char *RelayLastError(void);

#endif
