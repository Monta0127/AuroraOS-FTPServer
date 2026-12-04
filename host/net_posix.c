/* net_posix.c - ftpnet.h on a PC, with non-blocking POSIX sockets.
 *
 * Only for testing ftp.c with real FTP clients (curl, Python's ftplib). It
 * mimics the console's rules where they matter to the protocol code:
 *   - two channels, each holding one listener or one connection
 *   - a channel that was closed stays "busy" for a short while (the core
 *     needs time to finish a connection), then is free again
 *   - a listener takes exactly one connection
 */
#include "../src/ftpnet.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define CLOSE_DELAY_MS 80u

typedef struct {
  int lfd;       /* listening socket, -1 if none */
  int cfd;       /* connection, -1 if none */
  int pending;   /* a non-blocking connect is in progress */
  int eof;       /* recv() returned 0 */
  int err;       /* the connection failed or was reset */
  int closing;   /* we closed it; free again at free_at */
  uint32_t free_at;
  uint32_t peer_ip;
  uint16_t lport;
} Ch;

static Ch C[2] = {{-1, -1, 0, 0, 0, 0, 0, 0, 0}, {-1, -1, 0, 0, 0, 0, 0, 0, 0}};
static char g_err[64];
uint32_t g_host_ip = 0x7F000001u; /* what PASV tells the client */

uint32_t fn_millis(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

static void release(Ch *c) {
  if (c->lfd >= 0) close(c->lfd);
  if (c->cfd >= 0) close(c->cfd);
  c->lfd = c->cfd = -1;
  c->pending = c->eof = c->err = 0;
  c->lport = 0;
}

static int held(const Ch *c) { return c->lfd >= 0 || c->cfd >= 0; }

int fn_free(int ch) {
  Ch *c = &C[ch];
  if (c->closing) {
    if ((int32_t)(fn_millis() - c->free_at) < 0) return 0;
    c->closing = 0;
  }
  return !held(c);
}

int fn_listen(int ch, uint16_t port) {
  Ch *c = &C[ch];
  struct sockaddr_in a;
  int one = 1, fd;
  if (!fn_free(ch)) return FN_BUSY;
  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return FN_FAIL;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons(port);
  if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 1) != 0) {
    snprintf(g_err, sizeof g_err, "bind/listen %u: %s", port, strerror(errno));
    close(fd);
    return FN_FAIL;
  }
  nonblock(fd);
  c->lfd = fd;
  c->lport = port;
  return FN_OK;
}

int fn_connect(int ch, uint32_t ip, uint16_t port) {
  Ch *c = &C[ch];
  struct sockaddr_in a;
  int fd;
  if (!fn_free(ch)) return FN_BUSY;
  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return FN_FAIL;
  nonblock(fd);
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(ip);
  a.sin_port = htons(port);
  if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0 && errno != EINPROGRESS) {
    snprintf(g_err, sizeof g_err, "connect: %s", strerror(errno));
    close(fd);
    return FN_FAIL;
  }
  c->cfd = fd;
  c->pending = 1;
  c->peer_ip = ip;
  return FN_OK;
}

static void poll_conn(Ch *c) {
  if (c->lfd >= 0 && c->cfd < 0) {
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    int fd = accept(c->lfd, (struct sockaddr *)&a, &l);
    if (fd >= 0) {
      nonblock(fd);
      c->cfd = fd;
      c->peer_ip = ntohl(a.sin_addr.s_addr);
      close(c->lfd); /* one connection per listen */
      c->lfd = -1;
    }
  }
  if (c->pending && c->cfd >= 0) {
    int e = 0;
    socklen_t l = sizeof e;
    /* connect() finished when the socket becomes writable */
    fd_set w;
    struct timeval tv = {0, 0};
    FD_ZERO(&w);
    FD_SET(c->cfd, &w);
    if (select(c->cfd + 1, NULL, &w, NULL, &tv) > 0) {
      getsockopt(c->cfd, SOL_SOCKET, SO_ERROR, &e, &l);
      c->pending = 0;
      if (e) c->err = 1;
    }
  }
}

FnState fn_state(int ch) {
  Ch *c = &C[ch];
  if (c->closing) return FN_ENDED;
  if (!held(c)) return FN_IDLE;
  poll_conn(c);
  if (c->err) return FN_ENDED;
  if (c->cfd < 0 || c->pending) return FN_WAITING;
  return FN_OPEN;
}

int fn_read(int ch, void *buf, int max) {
  Ch *c = &C[ch];
  ssize_t n;
  if (fn_state(ch) != FN_OPEN || c->eof) return 0;
  n = recv(c->cfd, buf, (size_t)max, 0);
  if (n > 0) return (int)n;
  if (n == 0) { c->eof = 1; return 0; }
  if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) c->err = 1;
  return 0;
}

int fn_write(int ch, const void *buf, int len) {
  Ch *c = &C[ch];
  ssize_t n;
  if (fn_state(ch) != FN_OPEN) return 0;
  n = send(c->cfd, buf, (size_t)len, 0);
  if (n > 0) return (int)n;
  if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) c->err = 1;
  return 0;
}

int fn_tx_room(int ch) { return fn_state(ch) == FN_OPEN ? 16384 : 0; }
int fn_eof(int ch) { return C[ch].eof; }
int fn_ended_ok(int ch) { return !C[ch].err; }

void fn_close(int ch, int hard) {
  Ch *c = &C[ch];
  if (!held(c)) return;
  if (hard && c->cfd >= 0) {
    struct linger lg = {1, 0};
    setsockopt(c->cfd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
  }
  release(c);
  c->closing = 1;
  c->free_at = fn_millis() + CLOSE_DELAY_MS;
}

uint32_t fn_peer_ip(int ch) { return C[ch].peer_ip; }
uint16_t fn_local_port(int ch) { return C[ch].lport; }
uint32_t fn_local_ip(void) { return g_host_ip; }
void fn_tick(void) {}
void fn_shutdown(void) { fn_close(0, 1); fn_close(1, 1); }
const char *fn_error(void) { return g_err; }
void fn_set_log(void (*fn)(const char *line)) { (void)fn; }
void fn_set_window(uint32_t bytes) { (void)bytes; }
