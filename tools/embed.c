/* embed: turn a file into a C char array, so the runtime ships inside kodic.
 * usage: embed <symbol> <input> <output.c> */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: %s <symbol> <input> <output.c>\n", argv[0]);
        return 2;
    }
    FILE *in = fopen(argv[2], "rb"), *out = fopen(argv[3], "wb");
    if (!in || !out) {
        perror("embed");
        return 1;
    }
    fprintf(out, "/* generated from %s by tools/embed - do not edit */\nconst char %s[] = {", argv[2], argv[1]);
    int c;
    unsigned long n = 0;
    while ((c = fgetc(in)) != EOF) fprintf(out, "%s0x%02x,", n++ % 16 ? "" : "\n    ", (unsigned)c);
    fprintf(out, "\n    0x00\n};\n");
    if (ferror(in) || fclose(out) != 0) {
        perror("embed");
        return 1;
    }
    fclose(in);
    return 0;
}
