// Correlate two 48 kHz stereo 16-bit WAVs, searching the lag that maximises
// the correlation.  Usage: corr ours.wav ref.wav [seconds] [maxlag]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static short *load(const char *p, long *frames)
{
  FILE *f = fopen(p, "rb");
  if (!f) { perror(p); exit(1); }
  unsigned char h[44];
  if (fread(h, 1, 44, f) != 44) { fprintf(stderr, "%s: short\n", p); exit(1); }
  long rate = h[24] | (h[25] << 8) | (h[26] << 16);
  long ch = h[22] | (h[23] << 8);
  if (rate != 48000 || ch != 2) { fprintf(stderr, "%s: %ld Hz %ld ch\n", p, rate, ch); exit(1); }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f) - 44;
  fseek(f, 44, SEEK_SET);
  *frames = sz / 4;
  short *d = malloc(sizeof(short) * (*frames) * 2);
  if (fread(d, 4, *frames, f) != (size_t) *frames) { fprintf(stderr, "%s: read\n", p); exit(1); }
  fclose(f);
  return d;
}

int main(int argc, char **argv)
{
  if (argc < 3) { fprintf(stderr, "usage: corr ours ref [sec] [maxlag]\n"); return 1; }
  long fa, fb, n;
  short *a = load(argv[1], &fa), *b = load(argv[2], &fb);
  double sec = argc > 3 ? atof(argv[3]) : 30.0;
  long maxlag = argc > 4 ? atol(argv[4]) : 6000;
  long win = (long) (sec * 48000.0);
  if (win > fa - maxlag) win = fa - maxlag;
  if (win > fb) win = fb;
  double best[2] = {-2, -2};
  long bestlag[2] = {0, 0};
  for (int ch = 0; ch < 2; ch++) {
    for (long lag = -maxlag; lag <= maxlag; lag++) {
      double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
      long m = 0;
      for (long i = 0; i < win; i += 4) {
        long ia = i, ib = i + lag;
        if (ib < 0 || ib >= fb) continue;
        double x = a[ia * 2 + ch], y = b[ib * 2 + ch];
        sa += x; sb += y; saa += x * x; sbb += y * y; sab += x * y; m++;
      }
      if (m < 1000) continue;
      double ma = sa / m, mb = sb / m;
      double va = saa / m - ma * ma, vb = sbb / m - mb * mb;
      if (va <= 0 || vb <= 0) continue;
      double c = (sab / m - ma * mb) / sqrt(va * vb);
      if (c > best[ch]) { best[ch] = c; bestlag[ch] = lag; }
    }
    printf("%s %s ch%d lag %ld corr %.4f\n", argv[1], argv[2], ch, bestlag[ch], best[ch]);
  }
  return 0;
}
