/* ftp.h - the FTP server's protocol engine.
 *
 * Plain C, no console-specific calls: files go through the C library
 * (open/read/write, opendir, stat, ...) and the network through ftpnet.h. The
 * same code runs on the 3DS under AuroraOS and, for testing, on a PC.
 *
 * One client at a time (the console's Wi-Fi core can only listen on one
 * control connection), passive and active mode, no TLS.
 */
#ifndef FTP_H
#define FTP_H

#include <stdint.h>

typedef struct {
  const char *root; /* put before every path: "" on the console, a folder on a PC */
  uint16_t port;    /* control port */
  char user[32];
  char pass[64];
  int anonymous;    /* also accept "anonymous" / "ftp" with any password */
  int readonly;     /* refuse everything that changes the card */
  const char *version; /* shown in the 220 banner so the running build can be told without logging in; may be NULL */
} FtpConfig;

#define FTP_RECENT_MAX 8

/* One thing a client did that the screen shows: a finished file transfer, or a
 * change to the card (folder listings are not recorded). */
enum {
  FTP_ACT_DOWNLOAD = 1, /* a client downloaded a file */
  FTP_ACT_UPLOAD,       /* a client uploaded a file */
  FTP_ACT_CREATE,       /* a folder was made */
  FTP_ACT_DELETE,       /* a file or folder was deleted */
  FTP_ACT_RENAME,       /* renamed in the same folder: "old \xC2\xBB new" */
  FTP_ACT_MOVE          /* moved to another folder: "name \xC2\xBB /new/path" */
};

typedef struct {
  char name[96];  /* what to show; folders end in "/" */
  uint32_t bytes; /* downloads and uploads */
  uint8_t kind;   /* FTP_ACT_* */
  uint8_t ok;     /* 0: a transfer that failed or was cut off */
} FtpRecent;

typedef enum {
  FTP_STARTING = 0, /* before the first listen */
  FTP_LISTENING,    /* waiting for a client */
  FTP_CLIENT,       /* a client is connected */
  FTP_ERROR         /* cannot listen (see error) */
} FtpPhase;

typedef struct {
  FtpPhase phase;
  char client[16];       /* the client's address, while connected */
  int logged_in;
  char user[32];         /* who logged in */
  int transferring;      /* 0 none, 1 download, 2 upload, 3 listing */
  char file[96];         /* name of the file being moved */
  uint64_t xfer_bytes;   /* bytes moved so far in this transfer */
  uint64_t xfer_total;   /* its size, when known (0 if not) */
  uint64_t total_down;   /* bytes sent to clients since the app started */
  uint64_t total_up;     /* bytes received from clients */
  uint32_t sessions;     /* clients served */
  char last_cmd[80];     /* the last command line (no passwords) */
  const char *error;
  FtpRecent recent[FTP_RECENT_MAX]; /* newest first */
  int recent_n;
  uint32_t recent_seq;   /* goes up with every new entry, so a screen knows to redraw */
} FtpStatus;

void ftp_init(const FtpConfig *cfg);
/* Does whatever is ready, without waiting. Returns 1 if it moved data or
 * handled a command (call again at once), 0 if it was idle. */
int ftp_step(void);
const FtpStatus *ftp_status(void);
/* Called with each command a client sends ("USER bob", "RETR a.txt") and
 * with notes such as "client connected". Passwords are replaced by "***". */
void ftp_set_log(void (*fn)(const char *line));
/* Ends the session and releases both channels. */
void ftp_stop(void);

#endif
