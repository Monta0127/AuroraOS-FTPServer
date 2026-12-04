/* autoupdate.h - an app that updates itself from a small HTTP server.
 *
 * The server (tools/update_server.py on a PC, any web server works) holds:
 *
 *   manifest.txt      one line per app:   NAME BUILD SIZE CRC32
 *                     FTPServer 20261205031200 212616 a1b2c3d4
 *   NAME.bin          the app itself
 *
 * BUILD is a fixed-width number (YYYYMMDDHHMMSS from the build script), so a
 * newer build compares greater as text. When the server's build is newer than
 * the running one, the .bin is downloaded to NAME.bin.new, checked (size,
 * CRC-32, "AURC" magic) and only then put in place of the running app's own
 * file, the old one being kept as NAME.bak. A failed check leaves the app as it
 * was. The running app is already in RAM, so replacing its file is safe; the new
 * build runs the next time it is started.
 *
 * The network goes through UpdNet, so the logic runs on a PC too (host/).
 */
#ifndef AUTOUPDATE_H
#define AUTOUPDATE_H

#include <stddef.h>

typedef struct {
  /* GET a small text file into buf (0-terminated). Length, or -1 on failure. */
  int (*get)(const char *url, char *buf, size_t max);
  /* Save url to path (any size). 1 on success. progress may be NULL. */
  int (*download)(const char *url, const char *path,
                  void (*progress)(size_t done, size_t total));
  /* Why the last call failed. */
  const char *(*error)(void);
} UpdNet;

typedef struct {
  const char *base_url; /* "http://192.168.1.20:8000", no trailing slash needed */
  const char *name;     /* the app's name in the manifest: "FTPServer" */
  const char *build;    /* this binary's build id */
  const char *bin_path; /* this app's .bin on the card, to be replaced */
  const char *key;      /* the signing secret; NULL or "" = do not verify signatures */
  void (*status)(const char *text);               /* progress text for the screen; may be NULL */
  void (*progress)(size_t done, size_t total);    /* download progress; may be NULL */
} UpdCfg;

typedef enum {
  UPD_CURRENT = 0, /* nothing newer on the server */
  UPD_UPDATED,     /* the new build is installed; start the app again to run it */
  UPD_FAILED       /* could not check or install; the app is unchanged */
} UpdResult;

/* `msg` gets a one-line description of what happened. */
UpdResult autoupdate_check(const UpdCfg *cfg, const UpdNet *net, char *msg, size_t msgmax);

/* Exposed for tests. */
unsigned autoupdate_crc32_file(const char *path, size_t *size_out);

#endif
