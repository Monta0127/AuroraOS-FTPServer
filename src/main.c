/* FTP Server for AuroraOS: serves the SD card over FTP on the console's
 * Wi-Fi. Start it from the Home Menu (or Files / Terminal), connect with any
 * FTP client to the address shown on the top screen, log in with the user and
 * password shown there, and copy files.
 *
 * B: stop the server and go back     HOME: back to the Home Menu
 * X: the raw log instead of the activity list (D-pad: scroll it)
 *
 * The settings live in SD:/Aurora/Apps/C/FTPServer/ftpd.ini (made on the first
 * run, with a random password). See README.md.
 */
#include <aurora_app.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "autoupdate.h"
#include "build_info.h"
#include "ftp.h"
#include "ftpnet.h"

extern const UpdNet g_upd_net_sdk; /* upd_sdk.c */

#define BG        RGB(16, 18, 26)
#define PANEL     RGB(28, 32, 44)
#define TEXT      COLOR_WHITE
#define DIM       RGB(150, 158, 175)
#define GOOD      RGB(100, 232, 200)
#define WARN      RGB(255, 190, 80)
#define BAD       RGB(255, 100, 100)

#define LOG_LINES 200 /* lines kept for the raw log screen (the file has them all) */
#define LOG_WIDTH 80
#define LOG_VIEW  12  /* lines shown at once */

static char g_log[LOG_LINES][LOG_WIDTH + 1];
static int g_log_n;
static int g_log_off; /* how many lines the view is scrolled back from the newest; 0 = following */

static FILE *g_logf;
static uint32_t g_log_seq; /* goes up with every line, so the screen knows to redraw */

static void on_log(const char *line) {
  if (g_logf) { /* the full line with a timestamp, for finding out what happened */
    uint32_t t = sys_millis();
    fprintf(g_logf, "[%lu.%03lu] %s\n", (unsigned long)(t / 1000u), (unsigned long)(t % 1000u), line);
    fflush(g_logf);
  }
  g_log_seq++;
  if (g_log_off > 0) /* scrolled back: keep what is on the screen where it is */
    g_log_off++;
  if (g_log_n == LOG_LINES) {
    memmove(g_log[0], g_log[1], sizeof g_log[0] * (LOG_LINES - 1));
    g_log_n--;
  }
  snprintf(g_log[g_log_n++], sizeof g_log[0], "%s", line);
  if (g_log_off > (g_log_n > LOG_VIEW ? g_log_n - LOG_VIEW : 0))
    g_log_off = g_log_n > LOG_VIEW ? g_log_n - LOG_VIEW : 0;
}

/* dir +1: older lines, -1: newer. */
static void log_scroll(int dir) {
  int max = g_log_n > LOG_VIEW ? g_log_n - LOG_VIEW : 0;
  g_log_off += dir;
  if (g_log_off < 0)
    g_log_off = 0;
  if (g_log_off > max)
    g_log_off = max;
}

/* ------------------------------------------------------------ settings */

/* The self-update: where to look, and whether to. Settings in ftpd.ini. */
static char g_update_url[128] = DEFAULT_UPDATE_URL;
static int g_update_on = 1;

static void config_path(char *out, size_t max) {
  snprintf(out, max, "%s/ftpd.ini", app_dir());
}

static void config_defaults(FtpConfig *c) {
  memset(c, 0, sizeof *c);
  c->port = 21;
  snprintf(c->user, sizeof c->user, "aurora");
  srand((unsigned)(sys_micros() ^ (uint32_t)time(NULL)));
  snprintf(c->pass, sizeof c->pass, "%06u", 100000u + (unsigned)rand() % 900000u);
}

static void config_save(const FtpConfig *c) {
  char path[300];
  FILE *f;
  config_path(path, sizeof path);
  f = fopen(path, "w");
  if (!f)
    return;
  fprintf(f,
          "# FTP Server settings. Edit with the Files app or from a PC, then restart the app.\n"
          "port=%u\n"
          "user=%s\n"
          "pass=%s\n"
          "# anonymous=1 lets anyone in without a password. Only on a network you trust.\n"
          "anonymous=%d\n"
          "# readonly=1 lets clients download but not upload, delete or rename.\n"
          "readonly=%d\n"
          ,
          (unsigned)c->port, c->user, c->pass, c->anonymous, c->readonly);
  if (UPDATE_KEY[0]) /* a development build only: a published build has no update server */
    fprintf(f,
            "# The app updates itself from this server when it starts (hold L to skip once).\n"
            "# update=0 turns that off; update_url= is where build.sh's server runs.\n"
            "update=%d\n"
            "update_url=%s\n",
            g_update_on, g_update_url);
  fclose(f);
}

static void config_load(FtpConfig *c) {
  char path[300], line[160];
  FILE *f;
  config_defaults(c);
  config_path(path, sizeof path);
  f = fopen(path, "r");
  if (!f) {
    config_save(c); /* first run: write the defaults, random password included */
    return;
  }
  while (fgets(line, sizeof line, f)) {
    char *eq = strchr(line, '='), *e;
    if (line[0] == '#' || !eq)
      continue;
    *eq++ = 0;
    for (e = eq + strlen(eq); e > eq && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); e--)
      e[-1] = 0;
    if (!strcmp(line, "port")) {
      long p = strtol(eq, NULL, 10);
      if (p > 0 && p < 65536)
        c->port = (uint16_t)p;
    } else if (!strcmp(line, "user")) {
      snprintf(c->user, sizeof c->user, "%s", eq);
    } else if (!strcmp(line, "pass")) {
      snprintf(c->pass, sizeof c->pass, "%s", eq);
    } else if (!strcmp(line, "anonymous")) {
      c->anonymous = atoi(eq) != 0;
    } else if (!strcmp(line, "readonly")) {
      c->readonly = atoi(eq) != 0;
    } else if (!strcmp(line, "update")) {
      g_update_on = atoi(eq) != 0;
    } else if (!strcmp(line, "update_url")) {
      snprintf(g_update_url, sizeof g_update_url, "%s", eq);
    }
  }
  fclose(f);
}

/* ------------------------------------------------------------------ UI */

static void ellipsize(char *dst, size_t max, const char *src, size_t chars) {
  size_t n = strlen(src);
  if (n <= chars) {
    snprintf(dst, max, "%s", src);
  } else {
    snprintf(dst, max, "%.*s...", (int)(chars > 3 ? chars - 3 : chars), src);
  }
}

static void size_text(char *out, size_t max, uint64_t bytes) {
  if (bytes >= (1u << 20))
    snprintf(out, max, "%lu.%lu MB", (unsigned long)(bytes >> 20),
             (unsigned long)((bytes & ((1u << 20) - 1)) * 10 >> 20));
  else if (bytes >= 1024)
    snprintf(out, max, "%lu KB", (unsigned long)(bytes >> 10));
  else
    snprintf(out, max, "%lu B", (unsigned long)bytes);
}

static uint32_t g_speed_kbs;

/* How many bytes may be in flight (sent, not yet acknowledged) on a data
 * connection. Y cycles it, to find out what the console's Wi-Fi core copes with. */
/* The first SAFE_WINDOWS are safe; the rest let segments over 442 bytes out, which the
 * console's Wi-Fi cannot send (see above), and are only reachable with L + Y. */
static const uint32_t WINDOWS[] = {440, 256, 128, 0, 512, 1024};
#define SAFE_WINDOWS 3
/* Starts at 440 B. The console's Wi-Fi code cannot send a TCP segment with more than 442
 * bytes of data: the frame is padded to 128-byte blocks and written with one SDIO byte-mode
 * CMD53, whose length field is 9 bits (WiFi11.c, wifi_cmd53), so anything padded above 512
 * bytes is cut. The core sends up to 512 bytes per segment, so at most 440 bytes may be
 * outstanding. See docs/wifi-large-segments.md. */
static int g_win = 0;

static void window_text(char *out, size_t max) {
  if (WINDOWS[g_win])
    snprintf(out, max, "%u B", (unsigned)WINDOWS[g_win]);
  else
    snprintf(out, max, "no limit");
}

static void speed_update(const FtpStatus *st, uint32_t now) {
  static uint32_t t0;
  static uint64_t b0;
  static int was;
  if (!st->transferring) {
    was = 0;
    g_speed_kbs = 0;
    return;
  }
  if (!was) {
    was = 1;
    t0 = now;
    b0 = st->xfer_bytes;
    g_speed_kbs = 0;
    return;
  }
  if (now - t0 >= 500u) {
    uint64_t d = st->xfer_bytes >= b0 ? st->xfer_bytes - b0 : 0;
    g_speed_kbs = (uint32_t)(d * 1000u / (now - t0) >> 10);
    t0 = now;
    b0 = st->xfer_bytes;
  }
}

/* ------------------------------------------------------------------ screens
 *
 * Top: where to connect, who is connected, what is moving. Bottom: the files
 * that were transferred or changed (X: the raw log instead). Little text, no counters. */

#define MX     16                   /* side margin */
#define UPLOAD RGB(130, 170, 255)   /* the colour of an upload; a download is GOOD */
#define RENAME RGB(200, 160, 255)   /* a rename or a move */
#define HINT   RGB(104, 110, 126)   /* the quiet key hints at the bottom of a screen */

static int g_show_log;

/* The clock and the battery change slowly: asked for every couple of seconds. */
static char g_clock[8] = "";
static int g_batt = -1;
static uint32_t g_bar_t;

static void bar_update(uint32_t now) {
  SysTime t;
  if (g_clock[0] && now - g_bar_t < 2000u)
    return;
  g_bar_t = now;
  if (sys_time(&t))
    snprintf(g_clock, sizeof g_clock, "%02d:%02d", t.hour, t.minute);
  else
    snprintf(g_clock, sizeof g_clock, "--:--");
  g_batt = sys_battery();
}

/* `src` cut to fit `maxpx` pixels, with "..." (never in the middle of a UTF-8 character). */
static void fit_text(char *dst, size_t max, GfxFont font, const char *src, int maxpx) {
  size_t n = strlen(src);
  if (gfx_text_width(font, src) <= maxpx) {
    snprintf(dst, max, "%s", src);
    return;
  }
  if (n > max - 4)
    n = max - 4;
  while (n > 0) {
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
      n--;
    memcpy(dst, src, n);
    strcpy(dst + n, "...");
    if (gfx_text_width(font, dst) <= maxpx)
      return;
    n--;
  }
  snprintf(dst, max, "...");
}

/* A small triangle: pointing down for a download, up for an upload. */
static void draw_arrow(Screen s, int cx, int cy, int down, uint32_t color) {
  if (down)
    gfx_triangle(s, cx - 5, cy - 4, cx + 5, cy - 4, cx, cy + 5, color);
  else
    gfx_triangle(s, cx - 5, cy + 4, cx + 5, cy + 4, cx, cy - 5, color);
}

/* The little mark in front of a row of the activity list. */
static void draw_activity_icon(Screen s, int cx, int cy, const FtpRecent *r) {
  uint32_t c;
  switch (r->kind) {
  case FTP_ACT_DOWNLOAD:
    draw_arrow(s, cx, cy, 1, r->ok ? GOOD : BAD);
    break;
  case FTP_ACT_UPLOAD:
    draw_arrow(s, cx, cy, 0, r->ok ? UPLOAD : BAD);
    break;
  case FTP_ACT_CREATE: /* a plus */
    gfx_rect(s, cx - 5, cy - 1, 11, 3, GOOD);
    gfx_rect(s, cx - 1, cy - 5, 3, 11, GOOD);
    break;
  case FTP_ACT_DELETE: /* a cross */
    c = WARN;
    for (int d = -1; d <= 1; d++) {
      gfx_line(s, cx - 4 + d, cy - 4, cx + 4 + d, cy + 4, c);
      gfx_line(s, cx - 4 + d, cy + 4, cx + 4 + d, cy - 4, c);
    }
    break;
  default: /* renamed or moved: an arrow to the right */
    gfx_triangle(s, cx - 4, cy - 5, cx - 4, cy + 5, cx + 5, cy, RENAME);
    break;
  }
}

/* What is said at the right end of a row. */
static void activity_label(char *out, size_t max, const FtpRecent *r) {
  switch (r->kind) {
  case FTP_ACT_DOWNLOAD:
  case FTP_ACT_UPLOAD:
    if (r->ok)
      size_text(out, max, r->bytes);
    else
      snprintf(out, max, "failed");
    break;
  case FTP_ACT_CREATE:
    snprintf(out, max, "Created");
    break;
  case FTP_ACT_DELETE:
    snprintf(out, max, "Deleted");
    break;
  case FTP_ACT_RENAME:
    snprintf(out, max, "Renamed");
    break;
  default:
    snprintf(out, max, "Moved");
    break;
  }
}

static void draw_top(const FtpConfig *cfg, const FtpStatus *st) {
  char addr[48], tmp[96], a[24], b[24];
  const char *ip = net_address();
  int x;

  gfx_clear(SCREEN_TOP, BG);

  /* the name on the left; the clock and the battery on the right */
  gfx_print(SCREEN_TOP, MX, 10, FONT_TITLE, GOOD, "FTP Server");
  x = 400 - MX;
  if (g_batt >= 0) {
    snprintf(tmp, sizeof tmp, "%d%%", g_batt);
    x -= gfx_text_width(FONT_SMALL, tmp);
    gfx_print(SCREEN_TOP, x, 16, FONT_SMALL, DIM, "%s", tmp);
    x -= 14;
  }
  x -= gfx_text_width(FONT_SMALL, g_clock);
  gfx_print(SCREEN_TOP, x, 16, FONT_SMALL, DIM, "%s", g_clock);

  /* where to connect, and with what */
  gfx_round_rect(SCREEN_TOP, 12, 46, 376, 74, 10, PANEL);
  if (!ip[0])
    snprintf(addr, sizeof addr, "No network address");
  else
    snprintf(addr, sizeof addr, "ftp://%s:%u", ip, (unsigned)cfg->port);
  gfx_print(SCREEN_TOP, 26, 54, FONT_TITLE, ip[0] ? TEXT : BAD, "%s", addr);
  if (cfg->anonymous) {
    gfx_print(SCREEN_TOP, 26, 90, FONT_REGULAR, DIM, "Anonymous login");
  } else {
    x = 26;
    gfx_print(SCREEN_TOP, x, 94, FONT_SMALL, DIM, "User");
    x += gfx_text_width(FONT_SMALL, "User") + 6;
    gfx_print(SCREEN_TOP, x, 90, FONT_REGULAR, TEXT, "%s", cfg->user);
    x += gfx_text_width(FONT_REGULAR, cfg->user) + 26;
    gfx_print(SCREEN_TOP, x, 94, FONT_SMALL, DIM, "Password");
    x += gfx_text_width(FONT_SMALL, "Password") + 6;
    gfx_print(SCREEN_TOP, x, 90, FONT_REGULAR, TEXT, "%s", cfg->pass);
  }

  /* the state: a coloured dot and a few words */
  {
    uint32_t dot = DIM, text = TEXT;
    switch (st->phase) {
    case FTP_CLIENT:
      dot = GOOD;
      snprintf(tmp, sizeof tmp, "%s connected", st->client);
      break;
    case FTP_LISTENING:
      dot = WARN;
      snprintf(tmp, sizeof tmp, "Waiting for a client");
      break;
    case FTP_ERROR:
      dot = text = BAD;
      fit_text(tmp, sizeof tmp, FONT_BOLD, st->error && st->error[0] ? st->error : "Cannot start", 340);
      break;
    default:
      snprintf(tmp, sizeof tmp, "Starting...");
      break;
    }
    gfx_circle(SCREEN_TOP, MX + 5, 141, 5, dot);
    gfx_print(SCREEN_TOP, MX + 20, 132, FONT_BOLD, text, "%s", tmp);
  }

  /* the file being moved: its name, a bar, and how far */
  if (st->transferring == 1 || st->transferring == 2) {
    uint32_t color = st->transferring == 1 ? GOOD : UPLOAD;
    draw_arrow(SCREEN_TOP, MX + 5, 171, st->transferring == 1, color);
    fit_text(tmp, sizeof tmp, FONT_REGULAR, st->file, 400 - 2 * MX - 22);
    gfx_print(SCREEN_TOP, MX + 20, 162, FONT_REGULAR, TEXT, "%s", tmp);
    gfx_round_rect(SCREEN_TOP, MX, 190, 368, 8, 4, PANEL);
    if (st->xfer_total) {
      int w = (int)(368u * (st->xfer_bytes > st->xfer_total ? st->xfer_total : st->xfer_bytes) / st->xfer_total);
      if (w > 8)
        gfx_round_rect(SCREEN_TOP, MX, 190, w, 8, 4, color);
    } else { /* an upload does not say how long it is: a moving piece shows that it goes on */
      int px = (int)((sys_millis() / 6u) % (368u - 90u));
      gfx_round_rect(SCREEN_TOP, MX + px, 190, 90, 8, 4, color);
    }
    size_text(a, sizeof a, st->xfer_bytes);
    if (st->xfer_total) {
      size_text(b, sizeof b, st->xfer_total);
      gfx_print(SCREEN_TOP, MX, 203, FONT_SMALL, DIM, "%s of %s", a, b);
    } else {
      gfx_print(SCREEN_TOP, MX, 203, FONT_SMALL, DIM, "%s", a);
    }
    snprintf(tmp, sizeof tmp, "%lu KB/s", (unsigned long)g_speed_kbs);
    gfx_print(SCREEN_TOP, 400 - MX - gfx_text_width(FONT_SMALL, tmp), 203, FONT_SMALL, DIM, "%s", tmp);
  }

  /* the footer: how to leave, the build, and a note only when something is not as usual */
  gfx_print(SCREEN_TOP, MX, 221, FONT_SMALL, DIM, "B  Quit");
  snprintf(tmp, sizeof tmp, "%s", BUILD_ID);
  gfx_print(SCREEN_TOP, 400 - MX - gfx_text_width(FONT_SMALL, tmp), 221, FONT_SMALL, RGB(84, 90, 106), "%s", tmp);
  if (g_win >= SAFE_WINDOWS) {
    gfx_print(SCREEN_TOP, 100, 221, FONT_SMALL, BAD, "Unsafe send window: press Y");
  } else if (g_win != 0) {
    window_text(a, sizeof a);
    gfx_print(SCREEN_TOP, 100, 221, FONT_SMALL, DIM, "Send window %s", a);
  } else if (cfg->readonly) {
    gfx_print(SCREEN_TOP, 100, 221, FONT_SMALL, DIM, "Read-only");
  }
}

static void draw_bottom(const FtpStatus *st) {
  char tmp[96], sz[24];

  gfx_clear(SCREEN_BOTTOM, BG);
  if (g_show_log) {
    int end = g_log_n - g_log_off, start = end > LOG_VIEW ? end - LOG_VIEW : 0;
    gfx_print(SCREEN_BOTTOM, MX, 8, FONT_BOLD, DIM, "Log");
    for (int i = start; i < end; i++) {
      fit_text(tmp, sizeof tmp, FONT_SMALL, g_log[i], 320 - MX - 22);
      gfx_print(SCREEN_BOTTOM, MX, 32 + (i - start) * 15, FONT_SMALL, i == g_log_n - 1 ? TEXT : DIM, "%s", tmp);
    }
    if (g_log_n > LOG_VIEW) { /* a thin scroll bar: the thumb is at the bottom while following the newest line */
      int track = LOG_VIEW * 15, max = g_log_n - LOG_VIEW;
      int h = track * LOG_VIEW / g_log_n, y;
      if (h < 12)
        h = 12;
      y = 32 + (track - h) * (max - g_log_off) / max;
      gfx_round_rect(SCREEN_BOTTOM, 320 - 12, 32, 3, track, 1, PANEL);
      gfx_round_rect(SCREEN_BOTTOM, 320 - 12, y, 3, h, 1, DIM);
    }
    gfx_print(SCREEN_BOTTOM, MX, 221, FONT_SMALL, HINT, "X  Back");
    if (g_log_n > LOG_VIEW)
      gfx_print(SCREEN_BOTTOM, 320 - MX - gfx_text_width(FONT_SMALL, "Up / Down  Scroll"), 221, FONT_SMALL, HINT,
                "Up / Down  Scroll");
    return;
  }
  gfx_print(SCREEN_BOTTOM, MX, 221, FONT_SMALL, HINT, "X  Log");

  gfx_print(SCREEN_BOTTOM, MX, 12, FONT_BOLD, DIM, "Activity");
  if (!st->recent_n) {
    int w = gfx_text_width(FONT_REGULAR, "Nothing yet");
    gfx_print(SCREEN_BOTTOM, (320 - w) / 2, 112, FONT_REGULAR, RGB(96, 102, 118), "Nothing yet");
    return;
  }
  for (int i = 0; i < st->recent_n && i < 7; i++) {
    const FtpRecent *r = &st->recent[i];
    int y = 44 + i * 27, right = 320 - MX, sw;
    activity_label(sz, sizeof sz, r);
    sw = gfx_text_width(FONT_SMALL, sz);
    gfx_print(SCREEN_BOTTOM, right - sw, y + 3, FONT_SMALL, r->ok ? DIM : BAD, "%s", sz);
    draw_activity_icon(SCREEN_BOTTOM, MX + 5, y + 9, r);
    fit_text(tmp, sizeof tmp, FONT_REGULAR, r->name, right - sw - 12 - (MX + 20));
    gfx_print(SCREEN_BOTTOM, MX + 20, y, FONT_REGULAR, r->ok ? TEXT : BAD, "%s", tmp);
  }
}

/* A number that changes when anything the screens show changes: the screens are
 * only drawn again then (and once a second regardless, which also repairs the
 * picture after the Aurora Menu has been over it). Drawing less leaves the CPU to
 * the transfer, and saves the battery. */
static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static uint32_t ui_signature(const FtpStatus *st, const char *ip) {
  uint32_t h = 2166136261u;
  h = mix(h, (uint32_t)st->phase);
  h = mix(h, (uint32_t)st->transferring);
  h = mix(h, (uint32_t)(st->xfer_bytes >> 14)); /* every 16 KB */
  h = mix(h, g_speed_kbs);
  h = mix(h, st->recent_seq);
  h = mix(h, (uint32_t)g_win);
  h = mix(h, (uint32_t)g_show_log);
  h = mix(h, g_show_log ? g_log_seq : 0u);
  h = mix(h, g_show_log ? (uint32_t)g_log_off : 0u);
  h = mix(h, (uint32_t)g_batt);
  for (const char *c = g_clock; *c; c++)
    h = mix(h, (uint8_t)*c);
  for (const char *c = ip; *c; c++)
    h = mix(h, (uint8_t)*c);
  for (const char *c = st->client; *c; c++)
    h = mix(h, (uint8_t)*c);
  h = mix(h, (uint32_t)(uintptr_t)st->error);
  return h;
}

static const char *g_doing = "";

static void waiting(uint32_t ms) {
  gfx_clear(SCREEN_BOTTOM, BG);
  gfx_print(SCREEN_BOTTOM, 16, 16, FONT_BOLD, TEXT, "%s", g_doing);
  int a = (int)(ms / 100u) % 8;
  for (int i = 0; i < 8; i++)
    gfx_circle(SCREEN_BOTTOM, 160 + (i % 4 - 2) * 18 + 9, 120 + (i / 4) * 18 - 9, 6,
               i == a ? COLOR_AURORA : RGB(70, 74, 84));
  gfx_print(SCREEN_BOTTOM, 16, 200, FONT_SMALL, DIM, "%lu s", (unsigned long)(ms / 1000u));
  gfx_present();
}

static void screen_message(const char *title, const char *line1, const char *line2, const char *foot) {
  gfx_clear(SCREEN_TOP, BG);
  gfx_print(SCREEN_TOP, 14, 8, FONT_TITLE, GOOD, "FTP Server");
  gfx_print(SCREEN_TOP, 14, 70, FONT_BOLD, BAD, "%s", title);
  gfx_print(SCREEN_TOP, 14, 100, FONT_REGULAR, TEXT, "%s", line1);
  gfx_print(SCREEN_TOP, 14, 122, FONT_REGULAR, DIM, "%s", line2);
  gfx_print(SCREEN_TOP, 14, 210, FONT_SMALL, DIM, "%s", foot);
  gfx_clear(SCREEN_BOTTOM, BG);
}

static void upd_status(const char *text) { g_doing = text; }

static void upd_progress(size_t done, size_t total) {
  int w = total ? (int)(288u * (done > total ? total : done) / total) : 0;
  gfx_clear(SCREEN_BOTTOM, BG);
  gfx_print(SCREEN_BOTTOM, 16, 16, FONT_BOLD, TEXT, "Downloading the update...");
  gfx_round_rect(SCREEN_BOTTOM, 16, 100, 288, 16, 6, PANEL);
  if (w > 12)
    gfx_round_rect(SCREEN_BOTTOM, 16, 100, w, 16, 6, GOOD);
  gfx_print(SCREEN_BOTTOM, 16, 124, FONT_SMALL, DIM, "%lu of %lu KB", (unsigned long)(done >> 10),
            (unsigned long)(total >> 10));
  gfx_present();
}

/* Waits a while for a button, keeping HOME working. */
static void wait_or_press(uint32_t ms) {
  uint32_t t0 = sys_millis();
  while (sys_millis() - t0 < ms) {
    hid_scan();
    if (hid_keys_down() & (KEY_A | KEY_B | KEY_START))
      break;
    sys_sleep(20);
  }
}

/* Looks for a newer build on the update server and installs it. 1 if one was
 * installed: this run is then the old build, so the app ends and the new one
 * runs the next time it is started. */
static int run_update(void) {
  char msg[160], bin[300];
  UpdCfg uc;
  UpdResult r;

  if (!g_update_on || !g_update_url[0] || !UPDATE_KEY[0])
    return 0;
  hid_scan();
  if (hid_keys_held() & KEY_L) { /* hold L while starting to skip the check */
    on_log("update check skipped (L held)");
    return 0;
  }
  {
    const char *ap = app_path();
    snprintf(bin, sizeof bin, "%s", ap && ap[0] ? ap : "/Aurora/Apps/C/FTPServer.bin");
  }
  memset(&uc, 0, sizeof uc);
  uc.base_url = g_update_url;
  uc.name = "FTPServer";
  uc.build = BUILD_ID;
  uc.bin_path = bin;
  uc.key = UPDATE_KEY;
  uc.status = upd_status;
  uc.progress = upd_progress;

  g_doing = "Checking for updates...";
  net_on_wait(waiting);
  r = autoupdate_check(&uc, &g_upd_net_sdk, msg, sizeof msg);
  net_on_wait(NULL);
  on_log(msg);

  if (r == UPD_UPDATED) {
    gfx_clear(SCREEN_TOP, BG);
    gfx_print(SCREEN_TOP, 14, 8, FONT_TITLE, GOOD, "FTP Server");
    gfx_print(SCREEN_TOP, 14, 70, FONT_BOLD, GOOD, "Updated!");
    gfx_print(SCREEN_TOP, 14, 100, FONT_REGULAR, TEXT, "%s", msg);
    gfx_print(SCREEN_TOP, 14, 124, FONT_REGULAR, DIM, "Start FTP Server again from the Home Menu.");
    gfx_print(SCREEN_TOP, 14, 210, FONT_SMALL, DIM, "A: back to the Home Menu");
    gfx_clear(SCREEN_BOTTOM, BG);
    gfx_present();
    wait_or_press(10000u);
    return 1;
  }
  if (r == UPD_FAILED) { /* not fatal: the server just starts */
    char line[80];
    ellipsize(line, sizeof line, msg, 60);
    screen_message("Update check failed", line, "Starting the FTP server anyway.", "");
    gfx_present();
    wait_or_press(2500u);
  }
  return 0;
}

int main(void) {
  FtpConfig cfg;
  uint32_t last_ui = 0, last_hid = 0, last_rejoin = 0, last_sig = 0, last_draw = 0;
  bool online;

  config_load(&cfg);
  cfg.root = "";
  cfg.version = BUILD_ID;
  {
    char path[300];
    snprintf(path, sizeof path, "%s/ftpd.log", app_dir());
    g_logf = fopen(path, "w"); /* the last run's log; download it with FTP */
    on_log("FTP Server build " BUILD_ID);
  }

  /* Join the Wi-Fi network saved in Settings > Wi-Fi (about 25 s the first time). */
  for (;;) {
    g_doing = "Connecting to Wi-Fi...";
    net_on_wait(waiting);
    online = net_available() && net_connect();
    net_on_wait(NULL);
    if (online)
      break;
    screen_message("No network", net_error(), "Pick a network in Settings > Wi-Fi first.",
                   "A: try again    B: quit");
    gfx_present();
    if (hid_wait(KEY_A | KEY_B) & KEY_B)
      return 0;
  }

  if (run_update())
    return 0;

  ftp_init(&cfg);
  fn_set_window(WINDOWS[g_win]);
  ftp_set_log(on_log);
  on_log("FTP server starting");

  for (;;) {
    const FtpStatus *st;
    uint32_t now;
    int work = ftp_step();

    now = sys_millis();
    if (now - last_hid >= 10u) { /* reads the buttons and notices HOME and the lid */
      last_hid = now;
      hid_scan();
      if (hid_keys_down() & (KEY_B | KEY_START))
        break;
      if (hid_keys_down() & KEY_X) {
        g_show_log = !g_show_log;
        g_log_off = 0; /* the newest lines first */
      }
      if (g_show_log) { /* Up / Down scroll the log, holding repeats; Left / Right go a page at a time */
        static uint32_t next_scroll;
        uint32_t pressed = hid_keys_down(), held = hid_keys_held();
        int step = (held & KEY_UP) ? 1 : (held & KEY_DOWN) ? -1 : (held & KEY_LEFT) ? LOG_VIEW : (held & KEY_RIGHT) ? -LOG_VIEW : 0;
        if (step) {
          if (pressed & KEY_DPAD) {
            log_scroll(step);
            next_scroll = now + 350u; /* a pause before it repeats */
          } else if (now >= next_scroll) {
            log_scroll(step);
            next_scroll = now + 50u;
          }
        }
      }
      if (hid_keys_down() & KEY_Y) {
        char w[24];
        int unsafe_n = (int)(sizeof WINDOWS / sizeof WINDOWS[0]) - SAFE_WINDOWS;
        if (hid_keys_held() & KEY_L) /* L + Y: the experiment values, which break large downloads */
          g_win = g_win < SAFE_WINDOWS ? SAFE_WINDOWS : SAFE_WINDOWS + (g_win - SAFE_WINDOWS + 1) % unsafe_n;
        else
          g_win = g_win < SAFE_WINDOWS ? (g_win + 1) % SAFE_WINDOWS : 0;
        fn_set_window(WINDOWS[g_win]);
        window_text(w, sizeof w);
        { char m[40]; snprintf(m, sizeof m, "send window: %s", w); on_log(m); }
      }
    }
    st = ftp_status();
    /* The server could not listen (Wi-Fi dropped, say): join the network
     * again. Nothing is held in this state, so the join is allowed. */
    if (st->phase == FTP_ERROR && now - last_rejoin >= 20000u) {
      last_rejoin = now;
      g_doing = "Reconnecting to Wi-Fi...";
      net_on_wait(waiting);
      net_connect();
      net_on_wait(NULL);
      continue;
    }
    /* Look at what the screens show a few times a second; draw only if it changed. */
    if (now - last_ui >= (st->transferring ? 200u : g_show_log ? 50u : 100u)) { /* quicker while scrolling the log */
      uint32_t sig;
      last_ui = now;
      bar_update(now);
      speed_update(st, now);
      sig = ui_signature(st, net_address());
      if (sig != last_sig || now - last_draw >= 1000u) {
        last_sig = sig;
        last_draw = now;
        draw_top(&cfg, st);
        draw_bottom(st);
        gfx_present();
      }
    }
    if (!work)
      sys_sleep(1);
  }

  ftp_stop();
  return 0; /* back to the Home Menu */
}
