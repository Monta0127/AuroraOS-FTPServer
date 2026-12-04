/* upd_test.c - runs src/autoupdate.c on a PC, with curl as the network, for
 * host/test_update.py.
 *
 *   upd_test check BASE_URL NAME BUILD BIN_PATH KEY    -> prints "RESULT n" and "MSG text"
 *   upd_test sha256 FILE | upd_test hmac KEY BUILD FILE -> prints hex
 */
#include "../src/autoupdate.h"
#include "../src/sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_err[64] = "";

static int net_get(const char *url, char *buf, size_t max) {
  char cmd[600];
  FILE *p;
  size_t n;
  snprintf(cmd, sizeof cmd, "curl -sf --max-time 10 '%s' 2>/dev/null", url);
  p = popen(cmd, "r");
  if (!p) return -1;
  n = fread(buf, 1, max - 1, p);
  buf[n] = 0;
  if (pclose(p) != 0) { snprintf(g_err, sizeof g_err, "curl failed"); return -1; }
  return (int)n;
}

static int net_download(const char *url, const char *path, void (*progress)(size_t, size_t)) {
  char cmd[900];
  (void)progress;
  snprintf(cmd, sizeof cmd, "curl -sf --max-time 30 -o '%s' '%s' 2>/dev/null", path, url);
  if (system(cmd) != 0) { snprintf(g_err, sizeof g_err, "curl failed"); return 0; }
  return 1;
}

static const char *net_error(void) { return g_err; }

static void hexout(const uint8_t *d, size_t n) {
  for (size_t i = 0; i < n; i++) printf("%02x", d[i]);
  printf("\n");
}

int main(int argc, char **argv) {
  if (argc == 3 && !strcmp(argv[1], "sha256")) {
    FILE *f = fopen(argv[2], "rb");
    Sha256 s; uint8_t b[1000], out[32]; size_t n;
    if (!f) return 2;
    sha256_init(&s);
    while ((n = fread(b, 1, sizeof b, f)) > 0) sha256_update(&s, b, n);
    sha256_final(&s, out);
    hexout(out, 32);
    return 0;
  }
  if (argc == 5 && !strcmp(argv[1], "hmac")) {
    FILE *f = fopen(argv[4], "rb");
    HmacSha256 h; uint8_t b[777], out[32]; size_t n;
    if (!f) return 2;
    hmac_sha256_init(&h, argv[2], strlen(argv[2]));
    hmac_sha256_update(&h, argv[3], strlen(argv[3]));
    hmac_sha256_update(&h, "\n", 1);
    while ((n = fread(b, 1, sizeof b, f)) > 0) hmac_sha256_update(&h, b, n);
    hmac_sha256_final(&h, out);
    hexout(out, 32);
    return 0;
  }
  if (argc == 7 && !strcmp(argv[1], "check")) {
    UpdNet net = {net_get, net_download, net_error};
    UpdCfg cfg;
    char msg[200];
    UpdResult r;
    memset(&cfg, 0, sizeof cfg);
    cfg.base_url = argv[2]; cfg.name = argv[3]; cfg.build = argv[4];
    cfg.bin_path = argv[5]; cfg.key = argv[6];
    r = autoupdate_check(&cfg, &net, msg, sizeof msg);
    printf("RESULT %d\nMSG %s\n", (int)r, msg);
    return 0;
  }
  fprintf(stderr, "usage: see the file header\n");
  return 2;
}
