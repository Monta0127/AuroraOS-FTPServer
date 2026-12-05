/* ftp.c - the FTP server's protocol engine. See ftp.h.
 *
 * Everything is a small state machine driven by ftp_step(); nothing waits.
 *
 *   control connection (channel 0)   C_OFF -> C_LISTEN -> C_SESSION -> C_CLOSING
 *   data transfer (channel 1)        X_NONE -> [X_CONNECT] -> X_WAIT -> X_RUN -> X_FINISH
 *
 * A final "226 Transfer complete" is only sent once the data connection is
 * completely closed, so the client has every byte before it sees it, and the
 * data channel is free again for its next PASV.
 */
#include "ftp.h"
#include "ftpnet.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define VPATH_MAX    250    /* the SD card's path limit is 256 */
#define REAL_MAX     600
#define INBUF_SIZE   1024
#define OUTQ_SIZE    3072
#define XBUF_SIZE    16384
#define IDLE_MS      300000u /* a client that says nothing for 5 minutes is dropped */
#define DATA_WAIT_MS 20000u  /* the client has this long to open the data connection */
#define STALL_MS     60000u  /* a transfer that moves nothing for this long is aborted */
#define CLOSE_MS     8000u
#define PASV_WAIT_MS 9000u
#define LIST_BURST   24      /* directory entries made per pass, to keep the screen alive */
#define PASV_BASE    50000u
#define PASV_SPAN    2000u

typedef enum { C_OFF, C_LISTEN, C_SESSION, C_CLOSING } CtrlState;
typedef enum { X_NONE, X_CONNECT, X_WAIT, X_RUN, X_FINISH } XferState;
typedef enum { K_RETR, K_STOR, K_APPE, K_LIST, K_NLST, K_MLSD } XferKind;
typedef enum { D_NONE, D_PASV, D_PORT } DataMode;

static struct {
  FtpConfig cfg;
  FtpStatus st;
  void (*log)(const char *line);

  CtrlState cs;
  uint32_t cs_t, retry_ms;
  int close_after;           /* leave once the queued replies are out */

  uint8_t inb[INBUF_SIZE];
  int in_len;
  char line[INBUF_SIZE];
  int line_ready;
  uint32_t hold_until;       /* after a wrong password: nothing is read for a moment */

  char outq[OUTQ_SIZE];
  int out_len, out_pos;

  int logged, have_user, user_ok, anon, fails;
  char cwd[VPATH_MAX + 1];
  char rnfr[VPATH_MAX + 1];
  int have_rnfr;
  uint64_t rest;
  uint32_t last_act;

  DataMode dmode;
  uint32_t port_ip;
  uint16_t port_port;
  uint16_t pasv_port;
  uint32_t pasv_next;
  int pasv_wait, pasv_ext;
  uint32_t pasv_t;
  int sent_on;            /* channel 1 is listening on the control port to turn a second client away */
  uint32_t sent_t;

  XferState xs;
  XferKind xk;
  int fd;
  DIR *dir;
  char dirreal[REAL_MAX];
  uint8_t xbuf[XBUF_SIZE];
  int xlen, xpos, xdone;
  uint64_t xbytes;
  uint32_t xt, xprog;
  int fcode;
  char ftext[96];
} S;

/* ---------------------------------------------------------------- helpers */

static void logf_(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  if (!S.log)
    return;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  S.log(buf);
}

static void ip_text(uint32_t ip, char *out) {
  snprintf(out, 16, "%u.%u.%u.%u", (unsigned)(ip >> 24) & 255u,
           (unsigned)(ip >> 16) & 255u, (unsigned)(ip >> 8) & 255u,
           (unsigned)ip & 255u);
}

/* Milliseconds from `t` to `now`. `now` is read once at the start of a pass,
 * so a timestamp taken later in the same pass can be a little *after* it;
 * a plain unsigned subtraction would then wrap to ~49 days. */
static uint32_t since(uint32_t now, uint32_t t) {
  int32_t d = (int32_t)(now - t);
  return d < 0 ? 0u : (uint32_t)d;
}

static int streq_ct(const char *a, const char *b) {
  size_t la = strlen(a), lb = strlen(b), n = la > lb ? la : lb;
  unsigned d = (unsigned)(la ^ lb);
  for (size_t i = 0; i < n; i++)
    d |= (unsigned)((i < la ? a[i] : 0) ^ (i < lb ? b[i] : 0));
  return d == 0;
}

static const char *base_of(const char *p) {
  const char *s = strrchr(p, '/');
  return s && s[1] ? s + 1 : p;
}

/* The path a client wrote, made absolute and without "." and "..", inside the
 * root. 0, or -1 if it is too long. */
static int vresolve(const char *arg, char *out) {
  char tmp[2 * VPATH_MAX + 4];
  size_t la = strlen(arg);
  int n = 1;
  const char *p;
  if (la > VPATH_MAX)
    return -1;
  if (arg[0] == '/')
    memcpy(tmp, arg, la + 1);
  else
    snprintf(tmp, sizeof tmp, "%s/%s", S.cwd, arg);
  out[0] = '/';
  out[1] = 0;
  p = tmp;
  while (*p) {
    const char *e;
    size_t len;
    while (*p == '/')
      p++;
    if (!*p)
      break;
    for (e = p; *e && *e != '/'; e++)
      ;
    len = (size_t)(e - p);
    if (len == 1 && p[0] == '.') {
      /* stay */
    } else if (len == 2 && p[0] == '.' && p[1] == '.') {
      while (n > 1 && out[n - 1] != '/')
        n--;
      if (n > 1)
        n--;
    } else {
      if ((size_t)n + (n > 1 ? 1u : 0u) + len > VPATH_MAX)
        return -1;
      if (n > 1)
        out[n++] = '/';
      memcpy(out + n, p, len);
      n += (int)len;
    }
    out[n] = 0;
    p = e;
  }
  return 0;
}

static void real_of(const char *v, char *out, size_t max) {
  snprintf(out, max, "%s%s", S.cfg.root ? S.cfg.root : "", v);
}

/* ------------------------------------------------------------ the replies */

static void qput(const char *s, int n) {
  if (S.out_pos == S.out_len)
    S.out_pos = S.out_len = 0;
  if (S.out_len + n > OUTQ_SIZE)
    return; /* callers keep > 1 KB free before running a command */
  memcpy(S.outq + S.out_len, s, (size_t)n);
  S.out_len += n;
}

static void reply(int code, const char *fmt, ...) {
  char tmp[420];
  va_list ap;
  int n = snprintf(tmp, sizeof tmp, "%d ", code);
  va_start(ap, fmt);
  vsnprintf(tmp + n, sizeof tmp - (size_t)n - 3, fmt, ap);
  va_end(ap);
  n = (int)strlen(tmp);
  tmp[n++] = '\r';
  tmp[n++] = '\n';
  qput(tmp, n);
}

static void flush_out(void) {
  while (S.out_pos < S.out_len) {
    int room = fn_tx_room(FN_CTRL), n = S.out_len - S.out_pos, w;
    if (room <= 0)
      break;
    if (n > room)
      n = room;
    w = fn_write(FN_CTRL, S.outq + S.out_pos, n);
    if (w <= 0)
      break;
    S.out_pos += w;
  }
  if (S.out_pos == S.out_len)
    S.out_pos = S.out_len = 0;
}

/* --------------------------------------------------- data-side bookkeeping */

static int close_files(void) {
  int bad = 0;
  if (S.fd >= 0) {
    bad = close(S.fd) != 0;
    S.fd = -1;
  }
  if (S.dir) {
    closedir(S.dir);
    S.dir = NULL;
  }
  return bad ? -1 : 0;
}

/* Forget the passive listener / active target, closing whatever is open. */
static void data_drop(int hard) {
  if (!fn_free(FN_DATA))
    fn_close(FN_DATA, hard);
  S.dmode = D_NONE;
  S.pasv_wait = 0;
  S.sent_on = 0; /* the "second client" listener, if it was the one closed */
}

/* The transfer is over, one way or another: close the data connection, and
 * send `code` once it is gone (code 0: no reply). */
/* dst gets src, cut to fit without splitting a UTF-8 character. */
static void utf8_copy(char *dst, size_t max, const char *src) {
  size_t n = strlen(src);
  if (n >= max) {
    n = max - 1;
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
      n--;
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

/* Remembers something a client did, newest first, for the screen. */
static void push_recent(int kind, int ok, uint32_t bytes, const char *text) {
  FtpRecent *r;
  memmove(&S.st.recent[1], &S.st.recent[0], sizeof(FtpRecent) * (FTP_RECENT_MAX - 1));
  r = &S.st.recent[0];
  utf8_copy(r->name, sizeof r->name, text);
  r->bytes = bytes;
  r->kind = (uint8_t)kind;
  r->ok = ok ? 1 : 0;
  if (S.st.recent_n < FTP_RECENT_MAX)
    S.st.recent_n++;
  S.st.recent_seq++;
  if (kind >= FTP_ACT_CREATE)
    logf_("activity %d %s", kind, text);
}

/* A change to the card: a name, "/" after it for a folder. */
static void note_change(int kind, const char *name, int is_dir) {
  char t[300];
  snprintf(t, sizeof t, "%s%s", name, is_dir ? "/" : "");
  push_recent(kind, 1, 0, t);
}

static void record_recent(int ok) {
  if (S.xk != K_RETR && S.xk != K_STOR && S.xk != K_APPE)
    return;
  push_recent(S.xk == K_RETR ? FTP_ACT_DOWNLOAD : FTP_ACT_UPLOAD, ok, (uint32_t)S.xbytes, S.st.file);
}

static void xfer_end(int code, const char *text, int hard) {
  logf_("transfer %d: %lu bytes, %s", code, (unsigned long)S.xbytes, text);
  record_recent(code == 226);
  close_files();
  S.dmode = D_NONE;
  fn_close(FN_DATA, hard);
  S.fcode = code;
  snprintf(S.ftext, sizeof S.ftext, "%s", text);
  S.xs = X_FINISH;
  S.xt = fn_millis();
}

static void xfer_start(XferKind k, uint64_t total, const char *name, const char *fmt, ...) {
  char msg[160];
  va_list ap;
  S.xk = k;
  S.xbytes = 0;
  S.xt = S.xprog = fn_millis();
  S.xs = S.dmode == D_PORT ? X_CONNECT : X_WAIT;
  S.st.transferring = k == K_RETR ? 1 : (k == K_STOR || k == K_APPE) ? 2 : 3;
  S.st.xfer_bytes = 0;
  S.st.xfer_total = total;
  snprintf(S.st.file, sizeof S.st.file, "%s", name);
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  reply(150, "%s", msg);
}

/* ---------------------------------------------------------------- listing */

static const char *const MON[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static void tm_of(time_t t, struct tm *tm) {
  if (!gmtime_r(&t, tm))
    memset(tm, 0, sizeof *tm);
  if (tm->tm_mon < 0 || tm->tm_mon > 11)
    tm->tm_mon = 0;
}

static int fmt_line(char *out, int max, XferKind k, const char *name,
                    const struct stat *st) {
  int isdir = S_ISDIR(st->st_mode);
  struct tm tm;
  if (k == K_NLST)
    return snprintf(out, (size_t)max, "%s\r\n", name);
  tm_of(st->st_mtime, &tm);
  if (k == K_MLSD)
    return snprintf(out, (size_t)max,
                    "type=%s;size=%lu;modify=%04d%02d%02d%02d%02d%02d; %s\r\n",
                    isdir ? "dir" : "file", (unsigned long)st->st_size,
                    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                    tm.tm_min, tm.tm_sec, name);
  {
    char when[24];
    long d = (long)(time(NULL) - st->st_mtime);
    const char *perm =
        isdir ? (S.cfg.readonly ? "dr-xr-xr-x" : "drwxr-xr-x")
              : (S.cfg.readonly ? "-r--r--r--" : "-rw-r--r--");
    if (d < 0)
      d = -d;
    if (d < 15552000L) /* six months: show the time, as ls does */
      snprintf(when, sizeof when, "%s %2d %02d:%02d", MON[tm.tm_mon],
               tm.tm_mday, tm.tm_hour, tm.tm_min);
    else
      snprintf(when, sizeof when, "%s %2d  %4d", MON[tm.tm_mon], tm.tm_mday,
               tm.tm_year + 1900);
    return snprintf(out, (size_t)max, "%s 1 ftp ftp %10lu %s %s\r\n", perm,
                    isdir ? 0ul : (unsigned long)st->st_size, when, name);
  }
}

/* Adds directory entries to xbuf. Sets xdone at the end of the folder. */
static void fill_listing(void) {
  int burst = 0;
  while (!S.xdone && burst < LIST_BURST && S.xlen < XBUF_SIZE - 700) {
    struct dirent *e = S.dir ? readdir(S.dir) : NULL;
    char full[REAL_MAX + 270];
    struct stat sb;
    int n;
    if (!e) {
      S.xdone = 1;
      break;
    }
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
      continue;
    burst++;
    memset(&sb, 0, sizeof sb);
    if (S.xk != K_NLST) {
      snprintf(full, sizeof full, "%s/%s", S.dirreal, e->d_name);
      if (stat(full, &sb) != 0) {
        sb.st_mode = e->d_type == DT_DIR ? S_IFDIR : S_IFREG;
        sb.st_size = 0;
        sb.st_mtime = 0;
      }
    }
    n = fmt_line((char *)S.xbuf + S.xlen, XBUF_SIZE - S.xlen, S.xk, e->d_name, &sb);
    if (n > 0 && n < XBUF_SIZE - S.xlen)
      S.xlen += n;
  }
}

/* --------------------------------------------------------------- commands */

static void cmd_user(const char *arg) {
  S.logged = 0;
  S.have_user = 1;
  S.anon = 0;
  S.user_ok = 0;
  if (S.cfg.anonymous && (!strcasecmp(arg, "anonymous") || !strcasecmp(arg, "ftp"))) {
    S.anon = 1;
    S.user_ok = 1;
    reply(331, "Anonymous access: send your e-mail address as the password");
    return;
  }
  /* A wrong user name is only reported after the password, as usual. */
  S.user_ok = streq_ct(arg, S.cfg.user);
  reply(331, "Password required");
}

static void cmd_pass(const char *arg) {
  if (!S.have_user) {
    reply(503, "Login with USER first");
    return;
  }
  S.have_user = 0;
  if (S.anon || (S.user_ok && streq_ct(arg, S.cfg.pass))) {
    S.logged = 1;
    S.fails = 0;
    snprintf(S.st.user, sizeof S.st.user, "%s", S.anon ? "anonymous" : S.cfg.user);
    S.st.logged_in = 1;
    logf_("login: %s", S.st.user);
    reply(230, "Logged in");
    return;
  }
  S.fails++;
  S.hold_until = fn_millis() + 1500u;
  logf_("login failed");
  reply(530, "Login incorrect");
  if (S.fails >= 3)
    S.close_after = 1;
}

static void cmd_quit(const char *arg) {
  (void)arg;
  if (S.xs != X_NONE) {
    close_files();
    data_drop(1);
    S.xs = X_NONE;
    S.st.transferring = 0;
  }
  reply(221, "Goodbye");
  S.close_after = 1;
}

static void cmd_noop(const char *arg) {
  (void)arg;
  reply(200, "OK");
}

static void cmd_syst(const char *arg) {
  (void)arg;
  reply(215, "UNIX Type: L8");
}

static void cmd_feat(const char *arg) {
  static const char text[] =
      "211-Features:\r\n SIZE\r\n MDTM\r\n REST STREAM\r\n UTF8\r\n EPSV\r\n"
      " MLST type*;size*;modify*;\r\n211 End\r\n";
  (void)arg;
  qput(text, (int)sizeof text - 1);
}

static void cmd_opts(const char *arg) {
  if (!strncasecmp(arg, "UTF8", 4))
    reply(200, "UTF8 is always on");
  else if (!strncasecmp(arg, "MLST", 4)) /* the facts MLSD gives are fixed */
    reply(200, "MLST OPTS type;size;modify;");
  else
    reply(501, "Option not understood");
}

static void cmd_pwd(const char *arg) {
  char q[2 * VPATH_MAX + 2];
  int n = 0;
  (void)arg;
  for (const char *p = S.cwd; *p && n < (int)sizeof q - 2; p++) {
    if (*p == '"')
      q[n++] = '"';
    q[n++] = *p;
  }
  q[n] = 0;
  reply(257, "\"%s\" is the current directory", q);
}

static void cmd_cwd(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  if (vresolve(arg, v)) {
    reply(550, "Path too long");
    return;
  }
  real_of(v, real, sizeof real);
  if (stat(real, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
    reply(550, "%s: no such directory", base_of(v));
    return;
  }
  memcpy(S.cwd, v, strlen(v) + 1);
  reply(250, "Directory changed to %s", S.cwd);
}

static void cmd_cdup(const char *arg) {
  (void)arg;
  cmd_cwd("..");
}

static void cmd_type(const char *arg) {
  /* ASCII and binary are the same here: bytes go through as they are. */
  if (toupper((unsigned char)arg[0]) == 'A')
    reply(200, "Type set to A");
  else if (toupper((unsigned char)arg[0]) == 'I' || toupper((unsigned char)arg[0]) == 'L')
    reply(200, "Type set to I");
  else
    reply(504, "Type not supported");
}

static void cmd_mode(const char *arg) {
  if (toupper((unsigned char)arg[0]) == 'S')
    reply(200, "Mode set to S");
  else
    reply(504, "Only stream mode");
}

static void cmd_stru(const char *arg) {
  if (toupper((unsigned char)arg[0]) == 'F')
    reply(200, "Structure set to F");
  else
    reply(504, "Only file structure");
}

static void cmd_rest(const char *arg) {
  char *end;
  unsigned long v = strtoul(arg, &end, 10);
  if (end == arg || *end) {
    reply(501, "Bad offset");
    return;
  }
  S.rest = v;
  reply(350, "Restarting at %lu. Send RETR, STOR or APPE", v);
}

static const char *pasv_text(int ext, char *out, size_t max) {
  uint32_t ip = fn_local_ip();
  unsigned p = S.pasv_port;
  if (ext)
    snprintf(out, max, "Entering Extended Passive Mode (|||%u|)", p);
  else
    snprintf(out, max, "Entering Passive Mode (%u,%u,%u,%u,%u,%u)",
             (unsigned)(ip >> 24) & 255u, (unsigned)(ip >> 16) & 255u,
             (unsigned)(ip >> 8) & 255u, (unsigned)ip & 255u, p >> 8, p & 255u);
  return out;
}

/* Starts the passive listener, or says why not. 1 once it has replied. */
static int pasv_try(uint32_t now) {
  char t[96];
  int r;
  if (!fn_free(FN_DATA)) {
    if (since(now, S.pasv_t) > PASV_WAIT_MS) {
      S.pasv_wait = 0;
      reply(425, "Data connection is still closing, try again");
      return 1;
    }
    return 0;
  }
  if (!fn_local_ip()) {
    S.pasv_wait = 0;
    reply(425, "The console has no network address");
    return 1;
  }
  S.pasv_port = (uint16_t)(PASV_BASE + (S.pasv_next++ % PASV_SPAN));
  r = fn_listen(FN_DATA, S.pasv_port);
  if (r == FN_BUSY) {
    if (since(now, S.pasv_t) > PASV_WAIT_MS) {
      S.pasv_wait = 0;
      reply(425, "Cannot open a passive connection (busy)");
      return 1;
    }
    return 0;
  }
  S.pasv_wait = 0;
  if (r != FN_OK) {
    reply(425, "Cannot open a passive connection: %s", fn_error());
    return 1;
  }
  S.dmode = D_PASV;
  reply(S.pasv_ext ? 229 : 227, "%s", pasv_text(S.pasv_ext, t, sizeof t));
  return 1;
}

static void pasv_common(int ext) {
  uint32_t now = fn_millis();
  /* A listener nobody has used yet can simply be offered again. */
  if (S.dmode == D_PASV && fn_state(FN_DATA) == FN_WAITING) {
    char t[96];
    reply(ext ? 229 : 227, "%s", pasv_text(ext, t, sizeof t));
    return;
  }
  data_drop(1);
  S.pasv_wait = 1;
  S.pasv_ext = ext;
  S.pasv_t = now;
  pasv_try(now);
}

static void cmd_pasv(const char *arg) {
  (void)arg;
  pasv_common(0);
}

static void cmd_epsv(const char *arg) {
  if (!strcasecmp(arg, "ALL")) {
    reply(200, "OK");
    return;
  }
  if (*arg && strcmp(arg, "1")) {
    reply(522, "Only IPv4 (1)");
    return;
  }
  pasv_common(1);
}

/* An active-mode target. The address must be the client's own, so a client
 * cannot make the console connect to somebody else. */
static void set_port(uint32_t ip, unsigned port) {
  if (ip != fn_peer_ip(FN_CTRL)) {
    reply(504, "The address must be your own");
    return;
  }
  if (port < 1024u || port > 65535u) {
    reply(504, "Port not allowed");
    return;
  }
  data_drop(1);
  S.dmode = D_PORT;
  S.port_ip = ip;
  S.port_port = (uint16_t)port;
  reply(200, "Port command okay");
}

static void cmd_port(const char *arg) {
  unsigned v[6];
  int n = sscanf(arg, "%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
  if (n != 6) {
    reply(501, "Bad address");
    return;
  }
  for (int i = 0; i < 6; i++)
    if (v[i] > 255u) {
      reply(501, "Bad address");
      return;
    }
  set_port((v[0] << 24) | (v[1] << 16) | (v[2] << 8) | v[3], (v[4] << 8) | v[5]);
}

static void cmd_eprt(const char *arg) {
  /* |1|192.168.0.5|50000| (any delimiter) */
  char d = arg[0], ip[32];
  unsigned proto = 0, port = 0, a, b, c, e;
  const char *p = arg + 1;
  int n = 0;
  if (!d || sscanf(p, "%u", &proto) != 1) {
    reply(501, "Bad address");
    return;
  }
  if (proto != 1) {
    reply(522, "Only IPv4 (1)");
    return;
  }
  p = strchr(p, d);
  if (!p) {
    reply(501, "Bad address");
    return;
  }
  p++;
  while (*p && *p != d && n < (int)sizeof ip - 1)
    ip[n++] = *p++;
  ip[n] = 0;
  if (*p != d || sscanf(p + 1, "%u", &port) != 1 ||
      sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &e) != 4 || a > 255u || b > 255u ||
      c > 255u || e > 255u) {
    reply(501, "Bad address");
    return;
  }
  set_port((a << 24) | (b << 16) | (c << 8) | e, port);
}

static void list_common(const char *arg, XferKind k) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  if (S.dmode == D_NONE) {
    reply(425, "Use PASV or PORT first");
    return;
  }
  while (arg[0] == '-') { /* "-al" and friends are ignored */
    while (*arg && *arg != ' ')
      arg++;
    while (*arg == ' ')
      arg++;
  }
  if (*arg) {
    if (vresolve(arg, v)) {
      reply(550, "Path too long");
      return;
    }
  } else {
    memcpy(v, S.cwd, strlen(S.cwd) + 1);
  }
  real_of(v, real, sizeof real);
  if (stat(real, &sb) != 0) {
    reply(550, "%s: not found", base_of(v));
    return;
  }
  S.xlen = S.xpos = S.xdone = 0;
  S.xk = k;
  if (S_ISDIR(sb.st_mode)) {
    S.dir = opendir(real);
    if (!S.dir) {
      reply(550, "Cannot read the directory");
      return;
    }
    snprintf(S.dirreal, sizeof S.dirreal, "%s", real);
    if (S.dirreal[0] && S.dirreal[strlen(S.dirreal) - 1] == '/')
      S.dirreal[strlen(S.dirreal) - 1] = 0;
  } else {
    int n;
    if (k == K_MLSD) {
      reply(501, "Not a directory");
      return;
    }
    n = fmt_line((char *)S.xbuf, XBUF_SIZE, k, base_of(v), &sb);
    S.xlen = n > 0 ? n : 0;
    S.xdone = 1;
    S.dir = NULL;
  }
  xfer_start(k, 0, base_of(v), "Here comes the directory listing");
}

static void cmd_list(const char *arg) { list_common(arg, K_LIST); }
static void cmd_nlst(const char *arg) { list_common(arg, K_NLST); }
static void cmd_mlsd(const char *arg) { list_common(arg, K_MLSD); }

static void cmd_retr(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  uint64_t total;
  int fd;
  if (S.dmode == D_NONE) {
    reply(425, "Use PASV or PORT first");
    return;
  }
  if (vresolve(arg, v)) {
    reply(550, "Path too long");
    return;
  }
  real_of(v, real, sizeof real);
  if (stat(real, &sb) != 0 || S_ISDIR(sb.st_mode)) {
    reply(550, "%s: no such file", base_of(v));
    return;
  }
  fd = open(real, O_RDONLY);
  if (fd < 0) {
    reply(550, "Cannot open %s", base_of(v));
    return;
  }
  total = (uint64_t)sb.st_size;
  if (S.rest) {
    if (S.rest > total || lseek(fd, (off_t)S.rest, SEEK_SET) < 0) {
      close(fd);
      reply(554, "Bad restart offset");
      return;
    }
    total -= S.rest;
  }
  S.fd = fd;
  S.xlen = S.xpos = S.xdone = 0;
  xfer_start(K_RETR, total, base_of(v), "Opening BINARY mode data connection for %s (%lu bytes)",
             base_of(v), (unsigned long)total);
}

static void stor_common(const char *arg, int append) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  int fd, flags;
  if (S.dmode == D_NONE) {
    reply(425, "Use PASV or PORT first");
    return;
  }
  if (vresolve(arg, v)) {
    reply(550, "Path too long");
    return;
  }
  real_of(v, real, sizeof real);
  if (!strcmp(v, "/") || (stat(real, &sb) == 0 && S_ISDIR(sb.st_mode))) {
    reply(550, "%s is a directory", base_of(v));
    return;
  }
  flags = O_WRONLY | O_CREAT | (append ? O_APPEND : (S.rest ? 0 : O_TRUNC));
  fd = open(real, flags, 0666);
  if (fd < 0) {
    reply(550, "Cannot create %s", base_of(v));
    return;
  }
  if (S.rest && !append && lseek(fd, (off_t)S.rest, SEEK_SET) < 0) {
    close(fd);
    reply(554, "Bad restart offset");
    return;
  }
  S.fd = fd;
  S.xlen = S.xpos = S.xdone = 0;
  xfer_start(append ? K_APPE : K_STOR, 0, base_of(v),
             "Ok to send data for %s", base_of(v));
}

static void cmd_stor(const char *arg) { stor_common(arg, 0); }
static void cmd_appe(const char *arg) { stor_common(arg, 1); }

static void cmd_size(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  if (vresolve(arg, v) || (real_of(v, real, sizeof real), stat(real, &sb) != 0) ||
      S_ISDIR(sb.st_mode)) {
    reply(550, "Not a file");
    return;
  }
  reply(213, "%lu", (unsigned long)sb.st_size);
}

static void cmd_mdtm(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  struct tm tm;
  if (vresolve(arg, v) || (real_of(v, real, sizeof real), stat(real, &sb) != 0)) {
    reply(550, "Not found");
    return;
  }
  tm_of(sb.st_mtime, &tm);
  reply(213, "%04d%02d%02d%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1,
        tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static void cmd_dele(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  if (vresolve(arg, v) || (real_of(v, real, sizeof real), stat(real, &sb) != 0) ||
      S_ISDIR(sb.st_mode)) {
    reply(550, "Not a file");
    return;
  }
  if (unlink(real) != 0) {
    reply(550, "Cannot delete %s", base_of(v));
  } else {
    note_change(FTP_ACT_DELETE, base_of(v), 0);
    reply(250, "Deleted");
  }
}

static void cmd_mkd(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  if (vresolve(arg, v) || !strcmp(v, "/")) {
    reply(550, "Bad path");
    return;
  }
  real_of(v, real, sizeof real);
  if (mkdir(real, 0777) != 0) {
    reply(550, "Cannot create %s", base_of(v));
  } else {
    note_change(FTP_ACT_CREATE, base_of(v), 1);
    reply(257, "\"%s\" created", v);
  }
}

static void cmd_rmd(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  if (vresolve(arg, v) || !strcmp(v, "/")) {
    reply(550, "Bad path");
    return;
  }
  real_of(v, real, sizeof real);
  if (rmdir(real) != 0) {
    reply(550, "Cannot remove %s (not empty?)", base_of(v));
  } else {
    note_change(FTP_ACT_DELETE, base_of(v), 1);
    reply(250, "Removed");
  }
}

static void cmd_rnfr(const char *arg) {
  char v[VPATH_MAX + 1], real[REAL_MAX];
  struct stat sb;
  if (vresolve(arg, v) || !strcmp(v, "/") ||
      (real_of(v, real, sizeof real), stat(real, &sb) != 0)) {
    reply(550, "Not found");
    return;
  }
  memcpy(S.rnfr, v, strlen(v) + 1);
  S.have_rnfr = 1;
  reply(350, "Ready for RNTO");
}

static void cmd_rnto(const char *arg) {
  char v[VPATH_MAX + 1], from[REAL_MAX], to[REAL_MAX];
  if (!S.have_rnfr) {
    reply(503, "RNFR first");
    return;
  }
  S.have_rnfr = 0;
  if (vresolve(arg, v) || !strcmp(v, "/")) {
    reply(553, "Bad name");
    return;
  }
  real_of(S.rnfr, from, sizeof from);
  real_of(v, to, sizeof to);
  if (rename(from, to) != 0) {
    reply(550, "Cannot rename");
  } else {
    /* "old » new" in the same folder; "name » /new/path" when it moved elsewhere */
    char t[2 * VPATH_MAX + 16], parent_a[VPATH_MAX + 1], parent_b[VPATH_MAX + 1];
    struct stat sb;
    int is_dir = stat(to, &sb) == 0 && S_ISDIR(sb.st_mode);
    const char *slash;
    slash = strrchr(S.rnfr, '/');
    snprintf(parent_a, sizeof parent_a, "%.*s", (int)(slash ? slash - S.rnfr : 0), S.rnfr);
    slash = strrchr(v, '/');
    snprintf(parent_b, sizeof parent_b, "%.*s", (int)(slash ? slash - v : 0), v);
    if (!strcmp(parent_a, parent_b)) {
      snprintf(t, sizeof t, "%s \xC2\xBB %s%s", base_of(S.rnfr), base_of(v), is_dir ? "/" : "");
      push_recent(FTP_ACT_RENAME, 1, 0, t);
    } else {
      snprintf(t, sizeof t, "%s \xC2\xBB %s%s", base_of(S.rnfr), v, is_dir ? "/" : "");
      push_recent(FTP_ACT_MOVE, 1, 0, t);
    }
    reply(250, "Renamed");
  }
}

static void cmd_abor(const char *arg) {
  (void)arg;
  if (S.xs == X_NONE || S.xs == X_FINISH) {
    reply(226, "Nothing to abort");
    return;
  }
  reply(426, "Transfer aborted");
  reply(226, "Abort successful");
  close_files();
  S.dmode = D_NONE;
  fn_close(FN_DATA, 1);
  S.fcode = 0; /* both replies are already queued */
  S.xs = X_FINISH;
  S.xt = fn_millis();
}

static void cmd_stat(const char *arg) {
  char b[200];
  (void)arg;
  snprintf(b, sizeof b,
           "211-AuroraOS FTP server\r\n     Logged in as %s\r\n     %s\r\n"
           "     Sent %lu KB, received %lu KB\r\n211 End of status\r\n",
           S.st.user, S.cfg.readonly ? "Read-only" : "Read/write",
           (unsigned long)(S.st.total_down >> 10), (unsigned long)(S.st.total_up >> 10));
  qput(b, (int)strlen(b));
}

static void cmd_site(const char *arg) {
  if (!strncasecmp(arg, "CHMOD", 5))
    reply(200, "Permissions are not used on this card");
  else
    reply(502, "SITE command not implemented");
}

static void cmd_allo(const char *arg) {
  (void)arg;
  reply(202, "No need");
}

static void cmd_help(const char *arg) {
  (void)arg;
  reply(214, "USER PASS CWD CDUP PWD LIST NLST MLSD RETR STOR APPE REST SIZE MDTM "
             "DELE MKD RMD RNFR RNTO PASV EPSV PORT EPRT TYPE QUIT");
}

#define F_AUTH  1u /* needs a login */
#define F_WRITE 2u /* changes the card */
#define F_ARG   4u /* needs an argument */

typedef struct {
  const char *name;
  void (*fn)(const char *);
  unsigned flags;
} Cmd;

static const Cmd CMDS[] = {
    {"USER", cmd_user, F_ARG},
    {"PASS", cmd_pass, 0},
    {"QUIT", cmd_quit, 0},
    {"NOOP", cmd_noop, 0},
    {"SYST", cmd_syst, 0},
    {"FEAT", cmd_feat, 0},
    {"OPTS", cmd_opts, 0},
    {"HELP", cmd_help, 0},
    {"PWD", cmd_pwd, F_AUTH},
    {"XPWD", cmd_pwd, F_AUTH},
    {"CWD", cmd_cwd, F_AUTH | F_ARG},
    {"XCWD", cmd_cwd, F_AUTH | F_ARG},
    {"CDUP", cmd_cdup, F_AUTH},
    {"XCUP", cmd_cdup, F_AUTH},
    {"TYPE", cmd_type, F_AUTH | F_ARG},
    {"MODE", cmd_mode, F_AUTH | F_ARG},
    {"STRU", cmd_stru, F_AUTH | F_ARG},
    {"PASV", cmd_pasv, F_AUTH},
    {"EPSV", cmd_epsv, F_AUTH},
    {"PORT", cmd_port, F_AUTH | F_ARG},
    {"EPRT", cmd_eprt, F_AUTH | F_ARG},
    {"LIST", cmd_list, F_AUTH},
    {"NLST", cmd_nlst, F_AUTH},
    {"MLSD", cmd_mlsd, F_AUTH},
    {"RETR", cmd_retr, F_AUTH | F_ARG},
    {"STOR", cmd_stor, F_AUTH | F_ARG | F_WRITE},
    {"APPE", cmd_appe, F_AUTH | F_ARG | F_WRITE},
    {"REST", cmd_rest, F_AUTH | F_ARG},
    {"SIZE", cmd_size, F_AUTH | F_ARG},
    {"MDTM", cmd_mdtm, F_AUTH | F_ARG},
    {"DELE", cmd_dele, F_AUTH | F_ARG | F_WRITE},
    {"MKD", cmd_mkd, F_AUTH | F_ARG | F_WRITE},
    {"XMKD", cmd_mkd, F_AUTH | F_ARG | F_WRITE},
    {"RMD", cmd_rmd, F_AUTH | F_ARG | F_WRITE},
    {"XRMD", cmd_rmd, F_AUTH | F_ARG | F_WRITE},
    {"RNFR", cmd_rnfr, F_AUTH | F_ARG | F_WRITE},
    {"RNTO", cmd_rnto, F_AUTH | F_ARG | F_WRITE},
    {"ABOR", cmd_abor, F_AUTH},
    {"STAT", cmd_stat, F_AUTH},
    {"SITE", cmd_site, F_AUTH},
    {"ALLO", cmd_allo, F_AUTH},
};

/* A line from the client: "CMD arg". Commands that would need the data
 * channel while it is busy wait in `line` until the transfer is over. */
static void execute_line(void) {
  char name[12];
  const char *arg = S.line;
  size_t n = 0;
  const Cmd *c = NULL;
  int is_pass;

  while (*arg == ' ')
    arg++;
  while (*arg && *arg != ' ' && n < sizeof name - 1)
    name[n++] = (char)toupper((unsigned char)*arg++);
  name[n] = 0;
  while (*arg && *arg != ' ') /* a command name longer than any we know */
    arg++;
  while (*arg == ' ')
    arg++;

  is_pass = !strcmp(name, "PASS");
  snprintf(S.st.last_cmd, sizeof S.st.last_cmd, "%s%s%.60s", name, *arg ? " " : "",
           is_pass ? "***" : arg); /* only for the screen: cut to fit */
  logf_("%s", S.st.last_cmd);

  for (size_t i = 0; i < sizeof CMDS / sizeof CMDS[0]; i++)
    if (!strcmp(CMDS[i].name, name)) {
      c = &CMDS[i];
      break;
    }
  if (!c)
    reply(500, "Unknown command");
  else if ((c->flags & F_AUTH) && !S.logged)
    reply(530, "Please login with USER and PASS");
  else if ((c->flags & F_WRITE) && S.cfg.readonly)
    reply(550, "This server is read-only");
  else if ((c->flags & F_ARG) && !*arg)
    reply(501, "Missing argument");
  else
    c->fn(arg);

  if (strcmp(name, "REST"))
    S.rest = 0;
  if (strcmp(name, "RNFR"))
    S.have_rnfr = 0;
}

/* ---------------------------------------------------------- the transfer */

/* Moves data for the running transfer. 1 if anything moved. */
static int xfer_pump(uint32_t now) {
  int work = 0;
  uint32_t t0 = fn_millis();

  if (since(now, S.xprog) > STALL_MS) {
    xfer_end(426, "Transfer stalled", 1);
    return 1;
  }

  if (S.xk == K_STOR || S.xk == K_APPE) {
    for (;;) {
      int n = fn_read(FN_DATA, S.xbuf, XBUF_SIZE);
      if (n > 0) {
        int w = (int)write(S.fd, S.xbuf, (size_t)n);
        if (w != n) {
          xfer_end(552, "Cannot write the file (card full?)", 1);
          return 1;
        }
        S.xbytes += (uint64_t)n;
        S.st.total_up += (uint64_t)n;
        S.xprog = now;
        work = 1;
        if (since(fn_millis(), t0) > 6u)
          break;
        continue;
      }
      /* Nothing more to read right now. */
      if (fn_eof(FN_DATA) || (fn_state(FN_DATA) == FN_ENDED && fn_ended_ok(FN_DATA))) {
        int bad = close_files();
        xfer_end(bad ? 552 : 226, bad ? "Cannot write the file" : "Transfer complete", bad);
        return 1;
      }
      if (fn_state(FN_DATA) == FN_ENDED) {
        xfer_end(426, "Connection lost during the transfer", 1);
        return 1;
      }
      break;
    }
    return work;
  }

  /* RETR and the listings: send what is in xbuf, refill it, repeat. */
  for (;;) {
    int room, n, w;
    if (fn_state(FN_DATA) != FN_OPEN) {
      xfer_end(426, "Connection lost during the transfer", 1);
      return 1;
    }
    if (S.xpos >= S.xlen) {
      S.xpos = S.xlen = 0;
      if (S.xdone) {
        xfer_end(226, "Transfer complete", 0);
        return 1;
      }
      if (S.xk == K_RETR) {
        ssize_t r = read(S.fd, S.xbuf, XBUF_SIZE);
        if (r < 0) {
          xfer_end(451, "Read error", 1);
          return 1;
        }
        if (r == 0)
          S.xdone = 1;
        else
          S.xlen = (int)r;
      } else {
        fill_listing();
      }
      if (S.xlen == 0)
        continue; /* the end, or a pass that made no line */
    }
    room = fn_tx_room(FN_DATA);
    if (room <= 0)
      break;
    n = S.xlen - S.xpos;
    if (n > room)
      n = room;
    w = fn_write(FN_DATA, S.xbuf + S.xpos, n);
    if (w <= 0)
      break;
    S.xpos += w;
    S.xbytes += (uint64_t)w;
    S.st.total_down += (S.xk == K_RETR) ? (uint64_t)w : 0u;
    S.xprog = now;
    work = 1;
    if (since(fn_millis(), t0) > 6u)
      break;
  }
  return work;
}

static int xfer_step(uint32_t now) {
  int work = 0;
  switch (S.xs) {
  case X_CONNECT: { /* active mode: we connect out to the client */
    int r;
    if (!fn_free(FN_DATA)) {
      if (since(now, S.xt) > PASV_WAIT_MS)
        xfer_end(425, "The data channel is busy", 1);
      break;
    }
    r = fn_connect(FN_DATA, S.port_ip, S.port_port);
    if (r == FN_OK) {
      S.xs = X_WAIT;
      S.xt = now;
      work = 1;
    } else if (r != FN_BUSY || since(now, S.xt) > PASV_WAIT_MS) {
      xfer_end(425, "Cannot open the data connection", 1);
    }
    break;
  }
  case X_WAIT: {
    FnState st = fn_state(FN_DATA);
    if (st == FN_OPEN ||
        /* A client that sent a small file and closed at once may already be
         * "ended" with the bytes still waiting: the upload loop reads them. */
        (st == FN_ENDED && (S.xk == K_STOR || S.xk == K_APPE))) {
      S.xs = X_RUN;
      S.xprog = now;
      work = 1;
    } else if (st == FN_ENDED || st == FN_IDLE) {
      xfer_end(425, "The data connection failed", 1);
    } else if (since(now, S.xt) > DATA_WAIT_MS) {
      xfer_end(425, "No data connection was made", 1);
    }
    break;
  }
  case X_RUN:
    work = xfer_pump(now);
    break;
  case X_FINISH: {
    int done = 0;
    if (fn_free(FN_DATA)) {
      done = 1;
    } else if (since(now, S.xt) > CLOSE_MS) {
      fn_close(FN_DATA, 1);
      if (since(now, S.xt) > CLOSE_MS + 3000u)
        done = 1;
    }
    if (done) {
      logf_("data channel free after %ums", (unsigned)since(now, S.xt));
      if (S.fcode)
        reply(S.fcode, "%s", S.ftext);
      S.xs = X_NONE;
      S.st.transferring = 0;
      S.last_act = now;
      work = 1;
    }
    break;
  }
  case X_NONE:
    break;
  }
  S.st.xfer_bytes = S.xbytes;
  return work;
}

/* ---------------------------------------------------------------- session */

static void request_close(void) {
  S.close_after = 1;
  S.cs_t = fn_millis();
}

static void end_session(int hard) {
  close_files();
  S.xs = X_NONE;
  S.dmode = D_NONE;
  S.pasv_wait = 0;
  S.st.transferring = 0;
  fn_close(FN_DATA, 1);
  S.sent_on = 0;
  fn_close(FN_CTRL, hard);
  S.cs = C_CLOSING;
  S.cs_t = fn_millis();
  S.st.phase = FTP_LISTENING;
  S.st.logged_in = 0;
  S.st.client[0] = 0;
  S.st.user[0] = 0;
  logf_("client left");
}

static void session_begin(void) {
  uint32_t now = fn_millis();
  S.in_len = 0;
  S.line_ready = 0;
  S.out_len = S.out_pos = 0;
  S.logged = S.have_user = S.user_ok = S.anon = S.fails = 0;
  S.cwd[0] = '/';
  S.cwd[1] = 0;
  S.have_rnfr = 0;
  S.rest = 0;
  S.dmode = D_NONE;
  S.xs = X_NONE;
  S.pasv_wait = 0;
  S.close_after = 0;
  S.last_act = now;
  S.hold_until = 0;
  ip_text(fn_peer_ip(FN_CTRL), S.st.client);
  S.st.phase = FTP_CLIENT;
  S.st.sessions++;
  S.st.logged_in = 0;
  S.st.user[0] = 0;
  S.st.transferring = 0;
  S.st.last_cmd[0] = 0;
  logf_("client %s connected", S.st.client);
  if (S.cfg.version && S.cfg.version[0])
    reply(220, "AuroraOS FTP server ready (build %s)", S.cfg.version);
  else
    reply(220, "AuroraOS FTP server ready");
}

/* Moves one complete line from inb to `line`. */
static void take_line(void) {
  for (int i = 0; i < S.in_len; i++) {
    if (S.inb[i] != '\n')
      continue;
    {
      int n = 0, rest = S.in_len - (i + 1);
      for (int j = 0; j < i; j++) {
        uint8_t c = S.inb[j];
        if (c == 255u) { /* Telnet IAC: skip it and its option byte */
          if (j + 1 < i) {
            uint8_t o = S.inb[j + 1];
            j += (o >= 251u && o <= 254u) ? 2 : 1;
          }
          continue;
        }
        if (c == '\r' || c == 0)
          continue;
        if (n < (int)sizeof S.line - 1)
          S.line[n++] = (char)c;
      }
      S.line[n] = 0;
      memmove(S.inb, S.inb + i + 1, (size_t)rest);
      S.in_len = rest;
      S.line_ready = 1;
    }
    return;
  }
  if (S.in_len >= INBUF_SIZE) { /* no end of line in 1 KB: not a command */
    S.in_len = 0;
    reply(500, "Line too long");
  }
}

static int starts_with_cmd(const char *line, const char *cmd) {
  size_t n = strlen(cmd);
  return !strncasecmp(line, cmd, n) && (line[n] == 0 || line[n] == ' ');
}

/* The console accepts one control connection, so a client that opens a second one
 * (FileZilla does, for transfers) would just wait and time out. While the data
 * channel is idle it listens on the control port too, and answers a second client
 * at once with 421, which clients such as FileZilla take as "use one connection".
 * A transfer needs the channel back: PASV, PORT and the like drop this listener first. */
static void sentinel_step(uint32_t now) {
  if (S.sent_on) {
    FnState st = fn_state(FN_DATA);
    if (st == FN_OPEN) {
      static const char m[] = "421 Only one connection at a time: use your first connection.\r\n";
      fn_write(FN_DATA, m, (int)sizeof m - 1);
      fn_close(FN_DATA, 0);
      S.sent_on = 0;
      S.sent_t = now;
      logf_("second connection turned away");
    } else if (st != FN_WAITING) {
      fn_close(FN_DATA, 1);
      S.sent_on = 0;
      S.sent_t = now;
    }
    return;
  }
  if (S.xs != X_NONE || S.dmode != D_NONE || S.pasv_wait || S.close_after || since(now, S.sent_t) < 300u)
    return;
  S.sent_t = now;
  if (fn_free(FN_DATA) && fn_listen(FN_DATA, S.cfg.port) == FN_OK)
    S.sent_on = 1;
}

static int session_step(uint32_t now) {
  int work = 0, busy;
  FnState st;

  if (S.in_len < INBUF_SIZE) {
    int n = fn_read(FN_CTRL, S.inb + S.in_len, INBUF_SIZE - S.in_len);
    if (n > 0) {
      S.in_len += n;
      work = 1;
    }
  }
  if (!S.line_ready && !S.close_after && (int32_t)(now - S.hold_until) >= 0)
    take_line();

  busy = S.xs != X_NONE || S.pasv_wait;
  if (S.line_ready && !S.close_after && OUTQ_SIZE - S.out_len > 1100 &&
      (!busy || starts_with_cmd(S.line, "ABOR") || starts_with_cmd(S.line, "QUIT"))) {
    S.line_ready = 0;
    execute_line();
    if (S.close_after)
      request_close();
    S.last_act = now;
    work = 1;
  }

  if (S.pasv_wait && pasv_try(now))
    work = 1;
  if (S.xs != X_NONE && xfer_step(now))
    work = 1;
  sentinel_step(now);
  flush_out();

  st = fn_state(FN_CTRL);
  if (S.close_after) {
    if (S.out_len == 0) {
      end_session(0);
      return 1;
    }
    if (since(now, S.cs_t) > CLOSE_MS) {
      end_session(1);
      return 1;
    }
    return work;
  }
  if (st != FN_OPEN) { /* reset or timed out */
    end_session(1);
    return 1;
  }
  if (fn_eof(FN_CTRL) && S.in_len == 0 && !S.line_ready) { /* the client closed */
    end_session(0);
    return 1;
  }
  if (S.xs == X_NONE && !S.pasv_wait && since(now, S.last_act) > IDLE_MS) {
    reply(421, "Timeout: closing the connection");
    request_close();
  }
  return work;
}

/* -------------------------------------------------------------------- API */

void ftp_init(const FtpConfig *cfg) {
  memset(&S, 0, sizeof S);
  S.cfg = *cfg;
  S.fd = -1;
  S.cwd[0] = '/';
  S.cs = C_OFF;
  S.st.phase = FTP_STARTING;
  S.pasv_next = fn_millis();
}

void ftp_set_log(void (*fn)(const char *line)) {
  S.log = fn;
  fn_set_log(fn); /* the transport reports connection events too */
}

const FtpStatus *ftp_status(void) { return &S.st; }

int ftp_step(void) {
  uint32_t now = fn_millis();
  int work = 0;

  fn_tick();
  switch (S.cs) {
  case C_OFF:
    if (since(now, S.cs_t) >= S.retry_ms) {
      int r = fn_listen(FN_CTRL, S.cfg.port);
      S.cs_t = now;
      if (r == FN_OK) {
        S.cs = C_LISTEN;
        S.st.phase = FTP_LISTENING;
        S.st.error = NULL;
        logf_("listening on port %u", (unsigned)S.cfg.port);
      } else {
        S.st.error = fn_error();
        S.retry_ms = r == FN_BUSY ? 200u : 2000u;
        if (r != FN_BUSY)
          S.st.phase = FTP_ERROR;
      }
    }
    break;
  case C_LISTEN: {
    FnState st = fn_state(FN_CTRL);
    if (st == FN_OPEN) {
      S.cs = C_SESSION;
      session_begin();
      work = 1;
    } else if (st == FN_ENDED || st == FN_IDLE) { /* the listener was lost */
      fn_close(FN_CTRL, 1);
      S.cs = C_CLOSING;
      S.cs_t = now;
    }
    break;
  }
  case C_SESSION:
    work = session_step(now);
    break;
  case C_CLOSING:
    if (fn_free(FN_CTRL) && fn_free(FN_DATA)) {
      S.cs = C_OFF;
      S.cs_t = now;
      S.retry_ms = 0;
    } else if (since(now, S.cs_t) > CLOSE_MS) {
      fn_close(FN_CTRL, 1);
      fn_close(FN_DATA, 1);
      S.cs_t = now;
    }
    break;
  }
  return work;
}

void ftp_stop(void) {
  close_files();
  S.xs = X_NONE;
  fn_close(FN_DATA, 1);
  fn_close(FN_CTRL, 1);
  S.cs = C_OFF;
  S.st.phase = FTP_STARTING;
}
