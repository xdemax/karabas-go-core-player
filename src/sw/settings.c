// The player's own UI settings, kept in /musicplayer.cfg on the card the core owns:
//   spec=<0..3>   the analyzer style
//   chan=<0..5>   the channel-bar effect
//   vol=<0..64>
// The file is small and rewritten on change; no firmware/RPC dependency.
#include <string.h>
#include "settings.h"
#include "fs.h"

#define PATH "/musicplayer.cfg"

static int parse(const char *b, const char *key, int *out) {
  const char *p = b;
  size_t kl = strlen(key);
  while (*p) {
    const char *e = p;
    while (*e && *e != '\n') e++;
    if (!strncmp(p, key, kl)) {
      int v = 0;
      const char *q = p + kl;
      while (*q >= '0' && *q <= '9') v = v * 10 + (*q++ - '0');
      *out = v;
      return 1;
    }
    p = *e ? e + 1 : e;
  }
  return 0;
}

int settings_load(int *spec_style, int *chan_style, int *volume) {
  char b[96];
  int n = fs_load_file(PATH, b, sizeof(b) - 1);
  int v;
  if (n <= 0) return -1;
  b[n] = 0;
  if (parse(b, "spec=", &v) && v >= 0 && v <= 3) *spec_style = v;
  if (parse(b, "chan=", &v) && v >= 0 && v <= 5) *chan_style = v;
  if (parse(b, "vol=", &v) && v >= 0 && v <= 64) *volume = v;
  return 0;
}

static char *put_num(char *p, int v) {
  if (v > 99) v = 99;
  if (v >= 10) *p++ = (char) ('0' + v / 10);
  *p++ = (char) ('0' + v % 10);
  return p;
}

int settings_save(int spec_style, int chan_style, int volume) {
  char b[48], *p = b;
  memcpy(p, "spec=", 5); p += 5; p = put_num(p, spec_style); *p++ = '\n';
  memcpy(p, "chan=", 5); p += 5; p = put_num(p, chan_style); *p++ = '\n';
  memcpy(p, "vol=", 4);  p += 4; p = put_num(p, volume);     *p++ = '\n';
  return fs_save_file(PATH, b, (uint32_t) (p - b));
}
