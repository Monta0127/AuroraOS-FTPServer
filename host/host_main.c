/* host_main.c - runs the FTP server on a PC, for testing.
 *
 *   ftpd_host ROOT_DIR [PORT] [USER PASS] [--readonly] [--anon]
 */
#include "../src/ftp.h"
#include "../src/ftpnet.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }
static void on_log(const char *line) { fprintf(stderr, "[ftp] %s\n", line); }

int main(int argc, char **argv) {
  FtpConfig cfg;
  int pos = 0;
  memset(&cfg, 0, sizeof cfg);
  cfg.port = 2121;
  snprintf(cfg.user, sizeof cfg.user, "aurora");
  snprintf(cfg.pass, sizeof cfg.pass, "secret");
  if (argc < 2) {
    fprintf(stderr, "usage: %s ROOT_DIR [PORT] [USER PASS] [--readonly] [--anon]\n", argv[0]);
    return 2;
  }
  cfg.root = argv[1];
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "--readonly")) cfg.readonly = 1;
    else if (!strcmp(argv[i], "--anon")) cfg.anonymous = 1;
    else if (pos == 0) { cfg.port = (uint16_t)atoi(argv[i]); pos++; }
    else if (pos == 1) { snprintf(cfg.user, sizeof cfg.user, "%s", argv[i]); pos++; }
    else if (pos == 2) { snprintf(cfg.pass, sizeof cfg.pass, "%s", argv[i]); pos++; }
  }
  signal(SIGINT, on_sig);
  signal(SIGTERM, on_sig);
  signal(SIGPIPE, SIG_IGN);
  if (getenv("FTPD_WINDOW")) fn_set_window((uint32_t)atoi(getenv("FTPD_WINDOW")));
  ftp_init(&cfg);
  ftp_set_log(on_log);
  while (!g_stop) {
    if (!ftp_step())
      usleep(1000);
  }
  ftp_stop();
  return 0;
}
