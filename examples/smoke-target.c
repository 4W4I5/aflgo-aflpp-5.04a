/* smoke-target.c - self-contained target for the AFLGo pipeline test
   (examples/directed-smoke.sh).

   The fuzzing goal is the body of secret_sink(): it is reachable only
   through three gates on the input bytes. The sink is a single line so
   that every instruction in it shares one source line; the smoke test
   uses that line as the target. */

#include <stdio.h>

static unsigned char buf[8192];

__attribute__((noinline)) int secret_sink(const unsigned char *d, int l) { return (int)d[0] * 31 + (l > 3 ? d[l - 1] : 0); }

int main(int argc, char **argv) {
  if (argc < 2) return 1;
  FILE *f = fopen(argv[1], "rb");
  if (!f) return 1;
  int len = (int)fread(buf, 1, sizeof(buf), f);
  fclose(f);

  int r = 0;
  if (len >= 2 && buf[0] == 'G') {
    if (buf[1] == 'O') {
      if (len >= 4 && buf[2] == buf[3]) {
        r = secret_sink(buf, len);
      }
    }
  }

  /* Keep the result observable so no optimizer can drop secret_sink. */
  if (r == 12345678) printf("x\n");
  return 0;
}