/* autoupdate.c - see autoupdate.h. Plain C: files through the C library, the
 * network through UpdNet. */
#include "autoupdate.h"
#include "sha256.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MANIFEST_MAX 4096

static void say(const UpdCfg *cfg, const char *text) {
  if (cfg->status)
    cfg->status(text);
}

static void fail(char *msg, size_t max, const char *fmt, const char *a) {
  snprintf(msg, max, fmt, a ? a : "");
}

/* ------------------------------------------------------------------ CRC-32 */

static uint32_t g_crc_table[256];

static void crc_init(void) {
  if (g_crc_table[1])
    return;
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++)
      c = c & 1u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    g_crc_table[i] = c;
  }
}

unsigned autoupdate_crc32_file(const char *path, size_t *size_out) {
  static uint8_t buf[8192];
  uint32_t crc = 0xFFFFFFFFu;
  size_t total = 0;
  int fd = open(path, O_RDONLY);
  crc_init();
  if (size_out)
    *size_out = 0;
  if (fd < 0)
    return 0;
  for (;;) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n <= 0)
      break;
    for (ssize_t i = 0; i < n; i++)
      crc = g_crc_table[(crc ^ buf[i]) & 0xFFu] ^ (crc >> 8);
    total += (size_t)n;
  }
  close(fd);
  if (size_out)
    *size_out = total;
  return ~crc;
}

/* ---------------------------------------------------------------- manifest */

typedef struct {
  char build[24];
  unsigned long size;
  unsigned crc;
  char sig[65]; /* hex, "" if the line has none */
} Entry;

/* The line "NAME BUILD SIZE CRC" for `name`. */
static int find_entry(const char *manifest, const char *name, Entry *out) {
  size_t nl = strlen(name);
  const char *p = manifest;
  while (*p) {
    const char *eol = strchr(p, '\n');
    size_t len = eol ? (size_t)(eol - p) : strlen(p);
    if (len > nl && !strncmp(p, name, nl) && (p[nl] == ' ' || p[nl] == '\t')) {
      char line[160];
      char build[24];
      unsigned long size;
      unsigned crc;
      if (len >= sizeof line)
        len = sizeof line - 1;
      memcpy(line, p, len);
      line[len] = 0;
      char sig[80] = "";
      if (sscanf(line + nl, " %23s %lu %x %64s", build, &size, &crc, sig) >= 3) {
        snprintf(out->build, sizeof out->build, "%s", build);
        out->size = size;
        out->crc = crc;
        snprintf(out->sig, sizeof out->sig, "%s", sig);
        return 1;
      }
    }
    if (!eol)
      break;
    p = eol + 1;
  }
  return 0;
}

static void join_url(char *out, size_t max, const char *base, const char *file) {
  size_t n = strlen(base);
  while (n && base[n - 1] == '/')
    n--;
  snprintf(out, max, "%.*s/%s", (int)n, base, file);
}

/* HMAC-SHA-256 over "BUILD\n" + the file, as 64 hex digits. 0 if unreadable. */
static int hmac_file(const char *key, const char *build, const char *path, char hex[65]) {
  static uint8_t buf[8192];
  static const char digits[] = "0123456789abcdef";
  HmacSha256 h;
  uint8_t out[32];
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    return 0;
  hmac_sha256_init(&h, key, strlen(key));
  hmac_sha256_update(&h, build, strlen(build));
  hmac_sha256_update(&h, "\n", 1);
  for (;;) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n <= 0)
      break;
    hmac_sha256_update(&h, buf, (size_t)n);
  }
  close(fd);
  hmac_sha256_final(&h, out);
  for (int i = 0; i < 32; i++) {
    hex[2 * i] = digits[out[i] >> 4];
    hex[2 * i + 1] = digits[out[i] & 15];
  }
  hex[64] = 0;
  return 1;
}

/* -------------------------------------------------------------- the update */

UpdResult autoupdate_check(const UpdCfg *cfg, const UpdNet *net, char *msg, size_t msgmax) {
  static char manifest[MANIFEST_MAX];
  char url[300], tmp[300], bak[300];
  Entry e;
  size_t size = 0;
  unsigned crc;
  int fd, n;
  uint8_t magic[4] = {0, 0, 0, 0};

  if (!cfg->base_url || !cfg->base_url[0]) {
    snprintf(msg, msgmax, "update server not set");
    return UPD_CURRENT;
  }

  say(cfg, "Checking for updates...");
  join_url(url, sizeof url, cfg->base_url, "manifest.txt");
  n = net->get(url, manifest, sizeof manifest);
  if (n < 0) {
    fail(msg, msgmax, "update server: %s", net->error());
    return UPD_FAILED;
  }
  if (!find_entry(manifest, cfg->name, &e)) {
    fail(msg, msgmax, "%s is not in the server's manifest", cfg->name);
    return UPD_CURRENT;
  }
  if (strcmp(e.build, cfg->build) <= 0) { /* fixed-width digits: text order is time order */
    snprintf(msg, msgmax, "up to date (build %s)", cfg->build);
    return UPD_CURRENT;
  }

  snprintf(msg, msgmax, "downloading build %s", e.build);
  say(cfg, msg);
  snprintf(tmp, sizeof tmp, "%s.new", cfg->bin_path);
  snprintf(bak, sizeof bak, "%s.bak", cfg->bin_path);
  {
    char file[80];
    snprintf(file, sizeof file, "%s.bin", cfg->name);
    join_url(url, sizeof url, cfg->base_url, file);
  }
  unlink(tmp);
  if (!net->download(url, tmp, cfg->progress)) {
    fail(msg, msgmax, "download failed: %s", net->error());
    unlink(tmp);
    return UPD_FAILED;
  }

  /* Check before it can replace anything. */
  say(cfg, "Checking the download...");
  crc = autoupdate_crc32_file(tmp, &size);
  if (size != e.size) {
    snprintf(msg, msgmax, "wrong size: got %lu, expected %lu", (unsigned long)size, e.size);
    unlink(tmp);
    return UPD_FAILED;
  }
  if (crc != e.crc) {
    snprintf(msg, msgmax, "checksum mismatch (%08x, expected %08x)", crc, e.crc);
    unlink(tmp);
    return UPD_FAILED;
  }
  if (cfg->key && cfg->key[0]) { /* only a build signed with our key is installed */
    char mine[65];
    unsigned diff = 0;
    say(cfg, "Verifying the signature...");
    if (!e.sig[0]) {
      snprintf(msg, msgmax, "the update is not signed");
      unlink(tmp);
      return UPD_FAILED;
    }
    if (!hmac_file(cfg->key, e.build, tmp, mine)) {
      snprintf(msg, msgmax, "cannot read the download");
      unlink(tmp);
      return UPD_FAILED;
    }
    for (int i = 0; i < 64; i++)
      diff |= (unsigned)(mine[i] ^ e.sig[i]);
    if (diff || strlen(e.sig) != 64) {
      snprintf(msg, msgmax, "signature does not match: update refused");
      unlink(tmp);
      return UPD_FAILED;
    }
  }
  fd = open(tmp, O_RDONLY);
  if (fd >= 0) {
    if (read(fd, magic, 4) != 4)
      memset(magic, 0, 4);
    close(fd);
  }
  if (memcmp(magic, "AURC", 4) != 0) {
    snprintf(msg, msgmax, "the download is not an AuroraOS C app");
    unlink(tmp);
    return UPD_FAILED;
  }

  /* Swap: keep the old file as .bak so a bad build can be put back by hand. */
  say(cfg, "Installing...");
  unlink(bak);
  if (rename(cfg->bin_path, bak) != 0) {
    snprintf(msg, msgmax, "cannot back up the current app");
    unlink(tmp);
    return UPD_FAILED;
  }
  if (rename(tmp, cfg->bin_path) != 0) {
    rename(bak, cfg->bin_path); /* put the old one back */
    snprintf(msg, msgmax, "cannot install the new app");
    unlink(tmp);
    return UPD_FAILED;
  }
  snprintf(msg, msgmax, "updated to build %s", e.build);
  return UPD_UPDATED;
}
