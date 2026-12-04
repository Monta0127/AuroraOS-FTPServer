/* net_aurora.c - ftpnet.h on the console: the AuroraOS ARM11 core's two TCP
 * channels, driven through the OS's own AppNet / WifiTcp layers.
 *
 * Why not BSD sockets? The C SDK's sockets share ONE TCP connection for the
 * whole app, and FTP needs two at once (control + data). The core itself has
 * two channels (core 127 or later, "A second connection, and listening" in
 * docs/wifi.md), so this file talks to them directly, the way sdk/runtime/
 * app_socket.c talks to channel 0:
 *
 *   appnet_tcp_listen_channel(ch, port)   start a listener / appnet_tcp_open_channel
 *   wifi_tcp_select(ch) + wifi_tcp_*      move bytes on that channel
 *   appnet_tcp_release_channel(ch)        give the channel back
 *
 * Rules that come from the core (docs/wifi.md, src/os/WiFi11.c):
 *   - a listener takes ONE connection; after it ends, listen again
 *   - the core drops a channel the app has not "touched" (wifi_tcp_alive) for
 *     15 s, so fn_tick() must run all the time
 *   - wifi_tcp_select() is a global: every function here puts channel 0 back
 *     before returning, because AppNet and the SDK use channel 0 unselected
 *   - a network call that can be interrupted by HOME is wrapped in
 *     app_net_begin()/app_net_end(), as the SDK's own calls are, so a HOME
 *     press noticed meanwhile still leaves the app afterwards
 *   - when a connection ends without a clean close (the FIN was not
 *     acknowledged within 3 s, or a reset was asked for) the core sends a RST
 *     (tcp_end in WiFi11.c). So a soft close here first waits until every
 *     byte written has been acknowledged, and only then asks for the FIN.
 *
 * The state changes and closes are reported through fn_set_log(), because the
 * console side of all this has little track record (see README.md).
 */
/* The OS headers below (aurora.h) have their own COLOR_* macros; this file draws
 * nothing, so the SDK's are left out (the SDK runtime does the same). */
#define AURORA_APP_NO_COLORS
#include "ftpnet.h"

#include <aurora_app.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "appnet.h"
#include "wifi.h"

/* Defined by the SDK runtime (sdk/runtime/app_net.c), not in aurora_app.h. */
bool app_net_begin(void);
void app_net_end(void);

#define CLOSE_SOFT_MS   4500u /* a FIN gets this long, then it is reset (as the SDK does) */
#define CLOSE_GIVEUP_MS 6000u /* after this the channel is handed back anyway */
#define DRAIN_MS        6000u /* unacknowledged data gets this long before the connection is reset */
#define ALIVE_EVERY_MS  100u

typedef struct {
  uint8_t held;        /* AppNet has handed us this channel's rings */
  uint8_t closing;     /* fn_close() ran; waiting for the core to finish */
  uint8_t reset;       /* the reset was sent */
  uint8_t fin_pending; /* soft close waiting for the sent bytes to be acknowledged */
  int8_t last_state;   /* the core's state when last reported, -1 none */
  uint32_t close_t;    /* when the FIN / reset was asked for */
  uint32_t pend_t;     /* when a soft close began waiting */
  uint32_t open_t;     /* when the connection opened */
  uint32_t wrote;      /* bytes given to the core on this connection */
  uint32_t last_unacked; /* the unacknowledged count last reported while waiting */
  uint32_t unacked_t;  /* when it last changed */
} Chan;

static Chan C[2];
static char g_err[96];
static uint32_t g_alive_t;
static bool g_atexit;
static void (*g_log)(const char *line);
static uint32_t g_window; /* max unacknowledged bytes per connection; 0 = no limit */

static void set_err(const char *s) { snprintf(g_err, sizeof g_err, "%s", s ? s : ""); }

uint32_t fn_millis(void) { return sys_millis(); }
const char *fn_error(void) { return g_err; }
void fn_set_log(void (*fn)(const char *line)) { g_log = fn; }
void fn_set_window(uint32_t bytes) { g_window = bytes; }

static void tlog(const char *fmt, ...) {
  char buf[120];
  va_list ap;
  if (!g_log)
    return;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  g_log(buf);
}

extern void os_cache_sync(void);

#ifdef FTPD_SIM /* the PC test build has no console memory map: sim_core.c provides stand-ins */
extern WifiShared sim_shared;
extern WifiNetIo sim_netio;
#define CORE_SHARED ((const WifiShared *)&sim_shared)
#define CORE_NETIO  ((const WifiNetIo *)&sim_netio)
#else
#define CORE_SHARED ((const WifiShared *)WIFI_SHARED_ADDR)
#define CORE_NETIO  ((const WifiNetIo *)WIFI_NET_ADDR)
#endif

/* What the Wi-Fi core says it has done: data frames sent / received since it
 * joined, the send credits it has left (credits / the firmware's total) and the
 * segments it sent again. Tells "never sent" from "sent and lost". */
static void core_stats(char *out, size_t max) {
  const WifiShared *w = CORE_SHARED;
  const WifiNetIo *io = CORE_NETIO;
  os_cache_sync();
  snprintf(out, max, "txfr %u rxfr %u cred %u/%u resent %u", (unsigned)w->tx_frames,
           (unsigned)w->rx_frames, (unsigned)w->htc_credit, (unsigned)w->htc_credits,
           (unsigned)io->resent);
}

/* The core's state of a channel; channel 0 is selected again after. */
static uint32_t core_state(int ch) {
  uint32_t s;
  wifi_tcp_select((uint32_t)ch);
  s = wifi_tcp_state();
  wifi_tcp_select(0);
  return s;
}

static const char *state_name(uint32_t s) {
  return s == WIFI_TCP_IDLE ? "idle" : s == WIFI_TCP_CONNECTING ? "waiting" : s == WIFI_TCP_OPEN ? "open" : "closed";
}

/* Bytes written to the core and not yet acknowledged by the peer. */
static uint32_t unacked(int ch) {
  uint32_t room;
  wifi_tcp_select((uint32_t)ch);
  room = wifi_tcp_tx_room();
  wifi_tcp_select(0);
  return WIFI_TCP_TX - room;
}

static void core_close(int ch, uint32_t how) {
  wifi_tcp_select((uint32_t)ch);
  wifi_tcp_close(how);
  wifi_tcp_select(0);
}

/* Reports a change of the core's state once: the trace that tells what the
 * connection did (opened by whom, ended how). */
static void note_state(int ch) {
  Chan *c = &C[ch];
  uint32_t s = core_state(ch), now = sys_millis();
  if ((int)s == c->last_state)
    return;
  c->last_state = (int8_t)s;
  if (s == WIFI_TCP_OPEN) {
    uint32_t ip, port;
    wifi_tcp_select((uint32_t)ch);
    ip = wifi_tcp_peer_ip();
    port = wifi_tcp_peer_port();
    wifi_tcp_select(0);
    c->open_t = now;
    tlog("ch%d open: %u.%u.%u.%u:%u", ch, (unsigned)(ip >> 24) & 255u, (unsigned)(ip >> 16) & 255u,
         (unsigned)(ip >> 8) & 255u, (unsigned)ip & 255u, (unsigned)port);
  } else if (s == WIFI_TCP_CLOSED) {
    uint32_t st, rx;
    int eof;
    wifi_tcp_select((uint32_t)ch);
    st = wifi_tcp_end_status();
    eof = wifi_tcp_eof();
    rx = wifi_tcp_rx_ready();
    wifi_tcp_select(0);
    /* WIFI_NETS_*: 0 ok, 2 timeout, 10 reset by the peer */
    tlog("ch%d closed: status %u eof %d unread %u wrote %u after %ums", ch, (unsigned)st, eof,
         (unsigned)rx, (unsigned)c->wrote, (unsigned)(c->close_t ? now - c->close_t : 0));
  } else {
    tlog("ch%d %s", ch, state_name(s));
  }
}

static void release_now(int ch) {
  note_state(ch);
  appnet_tcp_release_channel((uint32_t)ch);
  C[ch].held = C[ch].closing = C[ch].reset = C[ch].fin_pending = 0;
}

static void shutdown_atexit(void) { fn_shutdown(); }

static int ready(void) {
  if (!app_from_home()) {
    set_err("Start the app from the Home Menu");
    return 0;
  }
  if (appnet_core_version() < AUDIO_TCP_LISTEN_VERSION) {
    set_err("AuroraOS too old: needs core 127+ (Beta 8)");
    return 0;
  }
  if (!appnet_ip()) {
    set_err("Not connected to Wi-Fi");
    return 0;
  }
  if (!g_atexit) {
    g_atexit = true;
    atexit(shutdown_atexit); /* HOME and return from main() both run this */
  }
  return 1;
}

/* After a failed appnet_tcp_*_channel(): is it worth trying again? */
static int map_failure(void) {
  set_err(appnet_error());
  return appnet_last_status() == WIFI_NETS_BUSY ? FN_BUSY : FN_FAIL;
}

int fn_free(int ch) {
  if (!C[ch].held)
    return 1;
  if (core_state(ch) == WIFI_TCP_CLOSED) {
    release_now(ch);
    return 1;
  }
  return 0;
}

static void chan_start(int ch) {
  memset(&C[ch], 0, sizeof C[ch]);
  C[ch].held = 1;
  C[ch].last_state = -1;
}

int fn_listen(int ch, uint16_t port) {
  int ok;
  if (!fn_free(ch))
    return FN_BUSY;
  if (!ready())
    return FN_FAIL;
  if (!app_net_begin())
    return FN_BUSY;
  ok = appnet_tcp_listen_channel((uint32_t)ch, port);
  app_net_end();
  if (!ok)
    return map_failure();
  chan_start(ch);
  tlog("ch%d listen %u", ch, (unsigned)port);
  return FN_OK;
}

int fn_connect(int ch, uint32_t ip, uint16_t port) {
  int ok;
  if (!fn_free(ch))
    return FN_BUSY;
  if (!ready())
    return FN_FAIL;
  if (!app_net_begin())
    return FN_BUSY;
  ok = appnet_tcp_open_channel((uint32_t)ch, ip, port, 10000u);
  app_net_end();
  if (!ok)
    return map_failure();
  chan_start(ch);
  tlog("ch%d connect %u.%u.%u.%u:%u", ch, (unsigned)(ip >> 24) & 255u, (unsigned)(ip >> 16) & 255u,
       (unsigned)(ip >> 8) & 255u, (unsigned)ip & 255u, (unsigned)port);
  return FN_OK;
}

FnState fn_state(int ch) {
  if (!C[ch].held)
    return FN_IDLE;
  if (C[ch].closing)
    return FN_ENDED;
  switch (core_state(ch)) {
  case WIFI_TCP_OPEN:
    return FN_OPEN;
  case WIFI_TCP_CLOSED:
    return FN_ENDED;
  default:
    return FN_WAITING; /* idle or connecting: a listener waiting for its SYN */
  }
}

int fn_read(int ch, void *buf, int max) {
  uint32_t n;
  if (!C[ch].held || C[ch].closing || max <= 0)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  n = wifi_tcp_read(buf, (uint32_t)max); /* works after the end, until the ring is empty */
  wifi_tcp_select(0);
  return (int)n;
}

int fn_tx_room(int ch) {
  uint32_t n = 0;
  if (!C[ch].held || C[ch].closing || core_state(ch) != WIFI_TCP_OPEN)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  n = wifi_tcp_tx_room();
  wifi_tcp_select(0);
  if (g_window) { /* keep at most g_window bytes in flight */
    uint32_t out = WIFI_TCP_TX - n;
    n = out >= g_window ? 0u : (n < g_window - out ? n : g_window - out);
  }
  return (int)n;
}

int fn_write(int ch, const void *buf, int len) {
  uint32_t n;
  if (len <= 0 || fn_tx_room(ch) <= 0)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  n = wifi_tcp_write(buf, (uint32_t)len);
  wifi_tcp_select(0);
  if (!C[ch].wrote && n) { /* the first bytes of this connection */
    char st2[64];
    core_stats(st2, sizeof st2);
    tlog("ch%d first write %u B: %s", ch, (unsigned)n, st2);
  }
  C[ch].wrote += n;
  return (int)n;
}

int fn_eof(int ch) {
  int e;
  if (!C[ch].held)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  e = wifi_tcp_eof();
  wifi_tcp_select(0);
  return e;
}

int fn_ended_ok(int ch) {
  uint32_t st;
  if (!C[ch].held)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  st = wifi_tcp_end_status();
  wifi_tcp_select(0);
  return st == WIFI_NETS_OK;
}

static void send_reset(int ch, const char *why) {
  Chan *c = &C[ch];
  core_close(ch, WIFI_TCP_ABORT);
  if (!c->closing || !c->close_t)
    c->close_t = sys_millis();
  c->closing = 1;
  c->reset = 1;
  c->fin_pending = 0;
  {
    char st2[64];
    core_stats(st2, sizeof st2);
    tlog("ch%d reset (%s), %u unacked, %s", ch, why, (unsigned)unacked(ch), st2);
  }
}

void fn_close(int ch, int hard) {
  Chan *c = &C[ch];
  uint32_t st;
  if (!c->held)
    return;
  st = core_state(ch);
  if (st == WIFI_TCP_CLOSED) {
    release_now(ch); /* what was not read is dropped */
    return;
  }
  if (hard || st != WIFI_TCP_OPEN) { /* a listener or a half-made connection can only be reset */
    if (!c->reset)
      send_reset(ch, hard ? "asked" : "not open");
    return;
  }
  if (c->closing)
    return;
  c->closing = 1;
  /* A FIN the peer does not acknowledge within 3 s ends in a RST from the
   * core, which makes a client throw away data it has not read yet. So the
   * FIN waits until everything written has been acknowledged. */
  if (unacked(ch)) {
    c->fin_pending = 1;
    c->pend_t = sys_millis();
    c->last_unacked = 0xFFFFFFFFu; /* so the first count is reported */
    tlog("ch%d FIN waits for %u unacked bytes", ch, (unsigned)unacked(ch));
  } else {
    core_close(ch, WIFI_TCP_FIN);
    c->close_t = sys_millis();
    tlog("ch%d FIN requested (wrote %u)", ch, (unsigned)c->wrote);
  }
}

uint32_t fn_peer_ip(int ch) {
  uint32_t v;
  if (!C[ch].held)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  v = wifi_tcp_peer_ip();
  wifi_tcp_select(0);
  return v;
}

uint16_t fn_local_port(int ch) {
  uint32_t v;
  if (!C[ch].held)
    return 0;
  wifi_tcp_select((uint32_t)ch);
  v = wifi_tcp_local_port();
  wifi_tcp_select(0);
  return (uint16_t)v;
}

uint32_t fn_local_ip(void) { return appnet_ip(); }

void fn_tick(void) {
  uint32_t now = sys_millis();
  if (now - g_alive_t >= ALIVE_EVERY_MS) {
    g_alive_t = now;
    for (int ch = 0; ch < 2; ch++)
      if (C[ch].held) {
        wifi_tcp_select((uint32_t)ch);
        wifi_tcp_alive();
        wifi_tcp_select(0);
      }
  }
  for (int ch = 0; ch < 2; ch++) {
    Chan *c = &C[ch];
    uint32_t t, st;
    if (!c->held)
      continue;
    st = core_state(ch);
    if (st == WIFI_TCP_CLOSED) {
      release_now(ch); /* reports the end first */
      continue;
    }
    note_state(ch);
    if (!c->closing)
      continue;
    if (c->fin_pending) { /* the soft close: FIN once the peer has acknowledged everything */
      uint32_t u = unacked(ch);
      if (u != c->last_unacked || now - c->unacked_t >= 1000u) { /* how the acks come in, if at all */
        char st2[64];
        c->last_unacked = u;
        c->unacked_t = now;
        core_stats(st2, sizeof st2);
        tlog("ch%d unacked %u +%ums %s", ch, (unsigned)u, (unsigned)(now - c->pend_t), st2);
      }
      if (!u) {
        core_close(ch, WIFI_TCP_FIN);
        c->fin_pending = 0;
        c->close_t = now;
        tlog("ch%d all acked after %ums, FIN requested (wrote %u)", ch, (unsigned)(now - c->pend_t),
             (unsigned)c->wrote);
      } else if (now - c->pend_t > DRAIN_MS) {
        send_reset(ch, "data never acknowledged");
      }
      continue;
    }
    t = now - c->close_t;
    if (t > CLOSE_SOFT_MS && !c->reset)
      send_reset(ch, "FIN not finished");
    if (t > CLOSE_GIVEUP_MS) /* the core did not finish: hand it back as the SDK does */
      release_now(ch);
  }
}

/* The app is leaving (HOME, B, return from main): end both connections the
 * way the SDK ends its own sockets: a FIN, then a reset after a moment. */
void fn_shutdown(void) {
  uint32_t t0 = sys_millis();
  for (int ch = 0; ch < 2; ch++)
    if (C[ch].held && core_state(ch) != WIFI_TCP_CLOSED)
      core_close(ch, core_state(ch) == WIFI_TCP_OPEN ? WIFI_TCP_FIN : WIFI_TCP_ABORT);
  for (;;) {
    int open = 0;
    for (int ch = 0; ch < 2; ch++)
      if (C[ch].held) {
        if (core_state(ch) != WIFI_TCP_CLOSED) {
          open = 1;
          wifi_tcp_select((uint32_t)ch);
          wifi_tcp_alive();
          wifi_tcp_select(0);
        } else {
          release_now(ch);
        }
      }
    if (!open || sys_millis() - t0 > 1000u)
      break;
  }
  for (int ch = 0; ch < 2; ch++)
    if (C[ch].held) {
      core_close(ch, WIFI_TCP_ABORT);
      release_now(ch);
    }
}
