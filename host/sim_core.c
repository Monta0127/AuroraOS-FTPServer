/* sim_core.c - a stand-in for AuroraOS's ARM11 TCP core and the AppNet /
 * WifiTcp functions in front of it, so src/net_aurora.c (the real file that
 * runs on the console) can be tested on a PC with real FTP clients.
 *
 * It models what docs/wifi.md says about the core:
 *   - two channels, each a listener (ONE connection per listen) or a client
 *   - rings: 16 KB to send, 32 KB received, shared through wifi_tcp_*
 *   - wifi_tcp_close(FIN): close after everything queued is acknowledged,
 *     which takes SIM_CLOSE_MS; ABORT: reset
 *   - the `alive` watchdog: no wifi_tcp_alive() for SIM_ALIVE_MS (15 s on the
 *     console) and the channel is dropped
 *   - AppNet refuses a channel the core still runs (WIFI_NETS_BUSY)
 * and it enforces the rules net_aurora.c must follow: channel 0 selected
 * whenever it calls AppNet, no WifiTcp call on a channel it does not hold,
 * app_net_begin()/end() balanced.
 *
 * Environment knobs:  SIM_CLOSE_MS (default 300), SIM_ALIVE_MS (15000),
 *                     SIM_LISTENER_ABORT_HANG=1 (the core ignores a reset sent
 *                     to a listener, as a worst case: it only goes away when
 *                     the watchdog fires)
 *
 * It models the behaviour the docs describe; it does not prove the real core
 * behaves that way.
 */
#define AURORA_APP_NO_COLORS
#include <aurora_app.h>

#include "appnet.h"
#include "wifi.h"

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
  int used;            /* started and not yet CLOSED */
  uint32_t state;
  int lfd, cfd;
  uint32_t close_req;
  uint32_t alive_t;
  int fin_sent;
  uint32_t finish_at;  /* when a FIN / reset completes */
  int eof;
  uint32_t end_status;
  uint32_t peer_ip, peer_port, local_port;
  int listener;
  uint8_t tx[WIFI_TCP_TX];
  uint32_t tx_head, tx_tail;
  uint8_t rx[WIFI_TCP_RX];
  uint32_t rx_head, rx_tail;
} Core;

static Core K[2];

/* stand-ins for the console's shared memory, read by net_aurora.c's trace */
WifiShared sim_shared;
WifiNetIo sim_netio;
void os_cache_sync(void) {}
static uint32_t g_sel;
static int g_held[2];
static int g_in_net;
static uint32_t g_last_status;
static char g_err[96];

static uint32_t env_ms(const char *name, uint32_t dflt) {
  const char *v = getenv(name);
  return v && *v ? (uint32_t)atoi(v) : dflt;
}
static uint32_t CLOSE_MS(void) { return env_ms("SIM_CLOSE_MS", 300); }
static uint32_t ALIVE_MS(void) { return env_ms("SIM_ALIVE_MS", WIFI_TCP_ALIVE_MS); }
static int HANG(void) { return env_ms("SIM_LISTENER_ABORT_HANG", 0) != 0; }

#define DIE(...) do { fprintf(stderr, "SIM VIOLATION: " __VA_ARGS__); fputc('\n', stderr); abort(); } while (0)

uint32_t sys_millis(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}
bool app_from_home(void) { return true; }
void sys_sleep(uint32_t ms) { usleep(ms * 1000u); }

static void nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

static void finish(Core *k, uint32_t status) {
  if (k->lfd >= 0) close(k->lfd);
  if (k->cfd >= 0) close(k->cfd);
  k->lfd = k->cfd = -1;
  k->state = WIFI_TCP_CLOSED;
  k->end_status = status;
  k->used = 0;
}

static void hard_close(Core *k) {
  if (k->cfd >= 0) {
    struct linger lg = {1, 0};
    setsockopt(k->cfd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
  }
}

/* The core's work between the ARM9's calls. */
static void pump(int ch) {
  Core *k = &K[ch];
  uint32_t now = sys_millis();
  if (!k->used || k->state == WIFI_TCP_CLOSED)
    return;
  if (now - k->alive_t > ALIVE_MS()) { /* the watchdog */
    hard_close(k);
    finish(k, WIFI_NETS_TIMEOUT);
    return;
  }
  if (k->close_req == WIFI_TCP_ABORT && !(k->listener && k->cfd < 0 && HANG())) {
    if (!k->finish_at)
      k->finish_at = now + 50u;
    if ((int32_t)(now - k->finish_at) >= 0) {
      hard_close(k);
      finish(k, WIFI_NETS_REFUSED);
    }
    return;
  }
  if (k->lfd >= 0 && k->cfd < 0) {
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    int fd = accept(k->lfd, (struct sockaddr *)&a, &l);
    if (fd >= 0) {
      nonblock(fd);
      k->cfd = fd;
      k->peer_ip = ntohl(a.sin_addr.s_addr);
      k->peer_port = ntohs(a.sin_port);
      close(k->lfd); /* one connection per listen */
      k->lfd = -1;
      k->state = WIFI_TCP_OPEN;
    }
    return;
  }
  if (k->cfd < 0)
    return;
  if (k->state == WIFI_TCP_CONNECTING) {
    fd_set w;
    struct timeval tv = {0, 0};
    FD_ZERO(&w);
    FD_SET(k->cfd, &w);
    if (select(k->cfd + 1, NULL, &w, NULL, &tv) > 0) {
      int e = 0;
      socklen_t l = sizeof e;
      getsockopt(k->cfd, SOL_SOCKET, SO_ERROR, &e, &l);
      if (e)
        finish(k, WIFI_NETS_REFUSED);
      else
        k->state = WIFI_TCP_OPEN;
    }
    return;
  }
  /* tx ring -> socket */
  while (k->tx_head != k->tx_tail && !k->fin_sent) {
    uint32_t pos = k->tx_tail & (WIFI_TCP_TX - 1u), n = k->tx_head - k->tx_tail;
    ssize_t w;
    if (n > WIFI_TCP_TX - pos)
      n = WIFI_TCP_TX - pos;
    w = send(k->cfd, k->tx + pos, n, 0);
    if (w <= 0) {
      if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        finish(k, WIFI_NETS_REFUSED);
        return;
      }
      break;
    }
    k->tx_tail += (uint32_t)w;
  }
  /* socket -> rx ring */
  while (!k->eof) {
    uint32_t room = WIFI_TCP_RX - (k->rx_head - k->rx_tail), pos = k->rx_head & (WIFI_TCP_RX - 1u);
    ssize_t r;
    if (!room)
      break;
    if (room > WIFI_TCP_RX - pos)
      room = WIFI_TCP_RX - pos;
    r = recv(k->cfd, k->rx + pos, room, 0);
    if (r > 0) {
      k->rx_head += (uint32_t)r;
    } else if (r == 0) {
      k->eof = 1;
    } else {
      if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        finish(k, WIFI_NETS_REFUSED);
        return;
      }
      break;
    }
  }
  /* FIN once everything is out */
  if (k->close_req == WIFI_TCP_FIN && !k->fin_sent && k->tx_head == k->tx_tail) {
    shutdown(k->cfd, SHUT_WR);
    k->fin_sent = 1;
    k->finish_at = now + CLOSE_MS();
  }
  if (k->fin_sent && (int32_t)(now - k->finish_at) >= 0)
    finish(k, WIFI_NETS_OK);
}

static Core *cur(const char *who) {
  if (!g_held[g_sel])
    DIE("%s on channel %u, which the app does not hold", who, g_sel);
  pump((int)g_sel);
  return &K[g_sel];
}

/* ------------------------------------------------------------- WifiTcp */

void wifi_tcp_select(uint32_t channel) { g_sel = channel == 1; }
uint32_t wifi_tcp_channel(void) { return g_sel; }
void wifi_tcp_setup(uint32_t ip, uint32_t port, uint32_t timeout_ms) { (void)ip; (void)port; (void)timeout_ms; }
uint32_t wifi_tcp_peer_ip(void) { return cur("peer_ip")->peer_ip; }
uint32_t wifi_tcp_peer_port(void) { return cur("peer_port")->peer_port; }
uint32_t wifi_tcp_local_port(void) { return cur("local_port")->local_port; }
uint32_t wifi_tcp_state(void) { return cur("state")->state; }
uint32_t wifi_tcp_end_status(void) { return cur("end_status")->end_status; }

uint32_t wifi_tcp_write(const void *p, uint32_t n) {
  Core *k = cur("write");
  const uint8_t *s = p;
  uint32_t room = WIFI_TCP_TX - (k->tx_head - k->tx_tail), done = 0;
  if (k->state == WIFI_TCP_CLOSED)
    return 0;
  if (n > room)
    n = room;
  for (; done < n; done++)
    k->tx[(k->tx_head + done) & (WIFI_TCP_TX - 1u)] = s[done];
  k->tx_head += done;
  pump((int)g_sel);
  return done;
}

static uint32_t rx_copy(void *p, uint32_t n, int consume) {
  Core *k = cur("read");
  uint8_t *d = p;
  uint32_t have = k->rx_head - k->rx_tail, i;
  if (n > have)
    n = have;
  for (i = 0; i < n; i++)
    d[i] = k->rx[(k->rx_tail + i) & (WIFI_TCP_RX - 1u)];
  if (consume)
    k->rx_tail += n;
  return n;
}
uint32_t wifi_tcp_read(void *p, uint32_t n) { return rx_copy(p, n, 1); }
uint32_t wifi_tcp_peek(void *p, uint32_t n) { return rx_copy(p, n, 0); }
uint32_t wifi_tcp_rx_ready(void) { Core *k = cur("rx_ready"); return k->rx_head - k->rx_tail; }
uint32_t wifi_tcp_tx_room(void) {
  Core *k = cur("tx_room");
  return k->state == WIFI_TCP_CLOSED ? 0 : WIFI_TCP_TX - (k->tx_head - k->tx_tail);
}
int wifi_tcp_eof(void) { Core *k = cur("eof"); return k->eof && k->rx_head == k->rx_tail; }
void wifi_tcp_close(uint32_t how) {
  Core *k = cur("close");
  if (how > k->close_req || how == WIFI_TCP_ABORT)
    k->close_req = how;
}
void wifi_tcp_alive(void) { Core *k = cur("alive"); k->alive_t = sys_millis(); }

/* -------------------------------------------------------------- AppNet */

static void err(const char *s) { snprintf(g_err, sizeof g_err, "%s", s); }
const char *appnet_error(void) { return g_err; }
u32 appnet_last_status(void) { return g_last_status; }
u32 appnet_core_version(void) { return 154; }
u32 appnet_ip(void) { return 0x7F000001u; }
int appnet_ready(void) { return 1; }

bool app_net_begin(void) {
  if (g_sel != 0)
    DIE("app_net_begin with channel %u selected", g_sel);
  if (g_in_net)
    DIE("app_net_begin nested");
  g_in_net = 1;
  return true;
}
void app_net_end(void) {
  if (!g_in_net)
    DIE("app_net_end without app_net_begin");
  g_in_net = 0;
}

int appnet_tcp_open_channel(u32 channel, u32 ip, u32 port, u32 timeout_ms) {
  Core *k;
  struct sockaddr_in a;
  int fd, one = 1;
  (void)timeout_ms;
  if (!g_in_net)
    DIE("appnet_tcp_open_channel outside app_net_begin/end");
  if (g_sel != 0)
    DIE("appnet_tcp_open_channel with channel %u selected", g_sel);
  if (channel > 1 || !port || port > 65535u)
    return 0;
  if (g_held[channel]) {
    g_last_status = WIFI_NETS_BUSY;
    err("TCP channel is in use");
    return 0;
  }
  k = &K[channel];
  if (k->used) {
    pump((int)channel);
    if (k->used) { /* the core still runs it */
      g_last_status = WIFI_NETS_BUSY;
      err("TCP channel is busy");
      return 0;
    }
  }
  memset(k, 0, sizeof *k);
  k->lfd = k->cfd = -1;
  k->alive_t = sys_millis();
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return 0;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  nonblock(fd);
  if (!ip) {
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 1) != 0) {
      close(fd);
      g_last_status = WIFI_NETS_NOLINK;
      err("listen failed");
      return 0;
    }
    k->lfd = fd;
    k->listener = 1;
    k->local_port = port;
  } else {
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons((uint16_t)port);
    connect(fd, (struct sockaddr *)&a, sizeof a);
    k->cfd = fd;
    k->peer_ip = ip;
    k->peer_port = port;
  }
  k->used = 1;
  k->state = WIFI_TCP_CONNECTING;
  g_held[channel] = 1;
  return 1;
}

int appnet_tcp_listen_channel(u32 channel, u32 port) {
  return appnet_tcp_open_channel(channel, 0, port, APPNET_TIMEOUT_MS);
}

void appnet_tcp_release_channel(u32 channel) {
  if (g_sel != 0)
    DIE("appnet_tcp_release_channel with channel %u selected", g_sel);
  if (channel < 2)
    g_held[channel] = 0;
}
