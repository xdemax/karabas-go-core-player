// Reference renderer for the S3M effect harness: libopenmpt through its C API.
//
// Everything the harness compares must come from the library the player is
// meant to follow: libopenmpt, straight through its C API.
//
//   ./ref_render song.s3m out.wav [seconds]
//
// Build: needs libopenmpt headers and library (Arch: libopenmpt).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <libopenmpt/libopenmpt.h>
#include <libopenmpt/libopenmpt_stream_callbacks_file.h>

#define RATE 48000

static void put32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE *f, uint16_t v) { fwrite(&v, 2, 1, f); }

int main(int argc, char **argv)
{
  if (argc >= 2 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v"))) {
    uint32_t v = openmpt_get_library_version();
    /* libopenmpt packs the version as 0x00MMmm00 | pp */
    printf("libopenmpt %u.%u.%u\n", (unsigned) (v >> 24) & 0xFFu,
           (unsigned) (v >> 16) & 0xFFu, (unsigned) v & 0xFFu);
    return 0;
  }
  if (argc < 3) { fprintf(stderr, "usage: %s song out.wav [seconds]\n", argv[0]); return 2; }
  double secs = argc > 3 ? atof(argv[3]) : 10.0;
  FILE *mf = fopen(argv[1], "rb");
  if (!mf) { perror(argv[1]); return 1; }

  int err = 0; const char *msg = NULL;
  openmpt_module *mod = openmpt_module_create2(openmpt_stream_get_file_callbacks(),
                                               mf, NULL, NULL, NULL, NULL, &err, &msg, NULL);
  if (!mod) { fprintf(stderr, "libopenmpt: %d %s\n", err, msg ? msg : ""); return 1; }
  openmpt_module_set_repeat_count(mod, getenv("REF_REPEAT") ? atoi(getenv("REF_REPEAT")) : 0);
  /* Optional: match the player's linear interpolation for A/B runs. */
  if (getenv("REF_IL"))
    openmpt_module_set_render_param(mod, OPENMPT_MODULE_RENDER_INTERPOLATIONFILTER_LENGTH,
                                    atoi(getenv("REF_IL")));

  int64_t total = (int64_t)(secs * RATE), done = 0;
  int16_t *buf = malloc(sizeof(int16_t) * 2 * (size_t) total);
  int poslog = getenv("REF_POSLOG") != NULL;
  int64_t nextlog = 0;
  while (done < total) {
    size_t n = (size_t)((total - done) > 4096 ? 4096 : (total - done));
    size_t got = openmpt_module_read_interleaved_stereo(mod, RATE, n, buf + done * 2);
    if (!got) break;
    done += (int64_t) got;
    if (poslog && done >= nextlog) {
      fprintf(stderr, "POS %lld order %d row %d speed %d bpm %g\n",
              (long long)(done / RATE), openmpt_module_get_current_order(mod),
              openmpt_module_get_current_row(mod),
              openmpt_module_get_current_speed(mod),
              openmpt_module_get_current_tempo2(mod));
      nextlog += RATE;
    }
  }

  FILE *f = fopen(argv[2], "wb");
  if (!f) { perror(argv[2]); return 1; }
  fwrite("RIFF", 1, 4, f); put32(f, (uint32_t)(36 + done * 4)); fwrite("WAVEfmt ", 1, 8, f);
  put32(f, 16); put16(f, 1); put16(f, 2); put32(f, RATE); put32(f, RATE * 4);
  put16(f, 4); put16(f, 16); fwrite("data", 1, 4, f); put32(f, (uint32_t)(done * 4));
  fwrite(buf, 4, (size_t) done, f);
  fclose(f);

  free(buf);
  openmpt_module_destroy(mod);
  fclose(mf);
  printf("%s: %lld frames\n", argv[2], (long long) done);
  return 0;
}
