/* upd_sdk.c - UpdNet (autoupdate.h) over the C SDK's HTTP functions. */
#include <aurora_app.h>

#include <string.h>

#include "autoupdate.h"

static int sdk_get(const char *url, char *buf, size_t max) {
  HttpResponse *r = http_get(url);
  size_t n;
  if (!r)
    return -1;
  if (r->status != 200) {
    http_free(r);
    return -1;
  }
  n = r->length < max - 1 ? r->length : max - 1;
  memcpy(buf, r->body, n);
  buf[n] = 0;
  http_free(r);
  return (int)n;
}

static int sdk_download(const char *url, const char *path,
                        void (*progress)(size_t done, size_t total)) {
  return http_download(url, path, progress) ? 1 : 0;
}

static const char *sdk_error(void) { return net_error(); }

const UpdNet g_upd_net_sdk = {sdk_get, sdk_download, sdk_error};
