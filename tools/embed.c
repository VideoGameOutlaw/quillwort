/* Turn source files into a C table: embed out.c file... */
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  FILE *out = fopen(argv[1], "w");
  if (!out) return 1;
  fprintf(out, "#include \"embedded.h\"\n");
  for (int i = 2; i < argc; i++) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) return fprintf(stderr, "cannot open %s\n", argv[i]), 1;
    fprintf(out, "static const unsigned char file%d[] = {", i);
    int c, n = 0;
    while ((c = fgetc(f)) != EOF) fprintf(out, n++ % 24 ? "%d," : "\n%d,", c);
    fprintf(out, "0};\n");
    fclose(f);
  }
  fprintf(out, "const Embedded embedded[] = {\n");
  for (int i = 2; i < argc; i++) {
    const char *base = strrchr(argv[i], '/');
    fprintf(out, "  {\"%s\", (const char *)file%d, sizeof file%d - 1},\n", base ? base + 1 : argv[i], i, i);
  }
  fprintf(out, "  {0, 0, 0}};\n");
  return fclose(out) != 0;
}
