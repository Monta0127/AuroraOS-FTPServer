/* ftpnet.h - the two TCP "channels" the FTP server needs.
 *
 * FTP uses a control connection and, beside it, a data connection. The
 * AuroraOS ARM11 core can hold exactly two TCP connections at once (channel 0
 * and channel 1, core 127 or later), and either one can listen. So:
 *
 *     FN_CTRL (0)  the control connection, listening on the FTP port
 *     FN_DATA (1)  the data connection: a passive-mode listener or an active
 *                  connection out to the client
 *
 * ftp.c only knows this interface. net_aurora.c implements it on the console
 * (appnet_tcp_*_channel / wifi_tcp_*), host/net_posix.c implements it with
 * POSIX sockets so the protocol code can be tested on a PC.
 *
 * Nothing here blocks for long: every call returns at once, and the caller is
 * expected to call fn_tick() often (at least every few seconds; the console's
 * core drops a connection that is not "touched" for 15 s).
 */
#ifndef FTPNET_H
#define FTPNET_H

#include <stdint.h>

enum { FN_CTRL = 0, FN_DATA = 1 };

typedef enum {
  FN_IDLE = 0, /* nothing started on this channel (it is free) */
  FN_WAITING,  /* listening for a peer, or our connect is in progress */
  FN_OPEN,     /* connected: bytes can flow */
  FN_ENDED     /* the connection is over; unread bytes may still be there */
} FnState;

#define FN_OK    0
#define FN_BUSY (-1) /* the channel is not free yet: try again shortly */
#define FN_FAIL (-2) /* it cannot be done (no network, old core, ...) */

/* Wait for a connection on `port`. */
int fn_listen(int ch, uint16_t port);
/* Connect out to ip:port (ip in host order, 192.168.0.5 = 0xC0A80005). */
int fn_connect(int ch, uint32_t ip, uint16_t port);

FnState fn_state(int ch);

/* Bytes that arrived, at most `max`; 0 when there are none right now. */
int fn_read(int ch, void *buf, int max);
/* Bytes accepted for sending (0 to len); the rest must be offered again. */
int fn_write(int ch, const void *buf, int len);
/* How many bytes fn_write() would take right now. */
int fn_tx_room(int ch);
/* The peer closed its side and everything it sent has been read. */
int fn_eof(int ch);
/* The connection ended cleanly (not reset, not timed out). Valid once
 * fn_state() says FN_ENDED. */
int fn_ended_ok(int ch);

/* End the connection: hard = reset now, otherwise a FIN once everything
 * queued has been acknowledged. Also cancels a listener. The channel is free
 * again when fn_free() says so. */
void fn_close(int ch, int hard);
/* 1 when the channel can start a new connection. */
int fn_free(int ch);

uint32_t fn_peer_ip(int ch);
uint16_t fn_local_port(int ch);
/* The console's own address (host order); 0 if it has none. */
uint32_t fn_local_ip(void);

/* Housekeeping; call it every pass of the main loop. */
void fn_tick(void);
/* Close everything (used when the app leaves). */
void fn_shutdown(void);
/* Milliseconds since an arbitrary start, for timeouts. */
uint32_t fn_millis(void);
/* A short reason for the last FN_FAIL, for the screen. */
const char *fn_error(void);
/* Limits how many bytes may be written to a connection before the peer has
 * acknowledged them (0 = no limit). A tuning knob for networks / cores that
 * stall when too much is in flight. */
void fn_set_window(uint32_t bytes);
/* Where the transport reports what the network did (a connection opened,
 * closed and how), for the on-screen log and ftpd.log. May be NULL. */
void fn_set_log(void (*fn)(const char *line));

#endif
