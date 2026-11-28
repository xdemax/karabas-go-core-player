// The core's OSD settings, kept by the firmware in /config/<core>.ini on SD1.
// The firmware only knows the items declared in core.json "osd": volume, spec,
// chan. The core reads them over RPC_CFG at start and writes them back when the
// user changes them with the keys (the firmware then saves the INI).
#include <string.h>
#include "settings.h"
#include "rpc.h"

#define SECT "player"

static char *put(char *p, const char *s) {
  while (s && *s) *p++ = *s++;
  *p++ = 0;
  return p;
}

static char *put_num(char *p, int v) {
  if (v < 0) v = 0;
  if (v > 99) v = 99;
  if (v >= 10) *p++ = (char) ('0' + v / 10);
  *p++ = (char) ('0' + v % 10);
  *p = 0;
  return p + 1;
}

/* one (found, string) item of the response; the string is bounded by the buffer */
static int get_value(const uint8_t **q, const uint8_t *end, char *out, int cap) {
  const uint8_t *s;
  int n = 0, found;
  if (*q >= end) return 0;
  found = *(*q)++;
  s = *q;
  while (*q < end && **q) (*q)++;
  if (*q < end) (*q)++;
  if (!found || cap <= 1) return found;
  while (s < *q && *s && n < cap - 1) out[n++] = (char) *s++;
  out[n] = 0;
  return found;
}

int settings_load(int *spec_style, int *chan_style, int *volume) {
  char req[96], *p = req;
  uint8_t resp[64];
  uint16_t rn = 0;
  char v[8];
  const uint8_t *q = resp, *end;
  if (!rpc_enabled()) return -1;
  p = put(p, "1");
  p = put(p, SECT); p = put(p, "spec");
  p = put(p, SECT); p = put(p, "chan");
  p = put(p, SECT); p = put(p, "volume");
  if (rpc_call(RPC_CFG, 0, req, (uint16_t) (p - req), resp, sizeof(resp), &rn, 200) != RPC_OK)
    return -1;
  end = resp + rn;
  v[0] = 0;
  if (get_value(&q, end, v, sizeof v) && v[0]) {
    int n = 0;
    for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++) n = n * 10 + (v[i] - '0');
    if (n >= 0 && n <= 3) *spec_style = n;
  }
  v[0] = 0;
  if (get_value(&q, end, v, sizeof v) && v[0]) {
    int n = 0;
    for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++) n = n * 10 + (v[i] - '0');
    if (n >= 0 && n <= 5) *chan_style = n;
  }
  v[0] = 0;
  if (get_value(&q, end, v, sizeof v) && v[0]) {
    int n = 0;
    for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++) n = n * 10 + (v[i] - '0');
    if (n >= 0 && n <= 64) *volume = n;
  }
  return 0;
}

int settings_save(int spec_style, int chan_style, int volume) {
  char req[192], *p = req;
  uint8_t resp[16];
  uint16_t rn = 0;
  int rc;
  if (!rpc_enabled()) return -1;
  p = put(p, "1");
  p = put(p, SECT); p = put(p, "spec");   p = put_num(p, spec_style);
  p = put(p, SECT); p = put(p, "chan");   p = put_num(p, chan_style);
  p = put(p, SECT); p = put(p, "volume"); p = put_num(p, volume);
  rc = rpc_call(RPC_CFG, 1, req, (uint16_t) (p - req), resp, sizeof(resp), &rn, 200);
  if (rc != RPC_OK) return rc;
  /* flush the settings to the INI (the firmware does it at once) */
  return rpc_call(RPC_CFG, 2, "1", 2, resp, sizeof(resp), &rn, 200) == RPC_OK ? 0 : -1;
}
