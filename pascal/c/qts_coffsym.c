/*
 * quickts static linking: gives every section symbol of a COFF object a
 * unique name, in place.
 *
 * clang-cl puts constants (__real@, __xmm@) and inline functions in COMDAT
 * sections that share their names (.rdata, .text, .pdata, .xdata) with the
 * object's main sections, each with a static section symbol of that name.
 * Free Pascal's internal linker looks symbols up by name inside an object,
 * so all those section symbols become one, and every relocation against the
 * main .rdata or .text resolves into the last COMDAT section instead: jump
 * tables, function tables and strings point to the wrong place.
 *
 * This tool renames each section symbol after the first of its name to
 * "$Snnnnn" (nnnnn = section number), which fits the 8-byte inline name, so
 * the string table and every offset stay the same. Section names and
 * contents are untouched.
 *
 *   qts_coffsym file.obj [file.obj ...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYM_SIZE 18
#define SEC_SIZE 40
#define IMAGE_SYM_CLASS_STATIC 3

static unsigned rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static unsigned long rd32(const unsigned char *p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
        ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

/* Name of a symbol or section: 8 inline bytes, or a string table entry
   ("/offset" for sections, 4 zero bytes + offset for symbols). */
static void get_name(const unsigned char *buf, size_t size, size_t strtab,
                     const unsigned char *field, int is_section, char *out,
                     size_t outlen)
{
    unsigned long off = 0;
    int is_long = 0;

    if (is_section && field[0] == '/') {
        char num[8];
        memcpy(num, field + 1, 7);
        num[7] = 0;
        off = strtoul(num, NULL, 10);
        is_long = 1;
    } else if (!is_section && rd32(field) == 0) {
        off = rd32(field + 4);
        is_long = 1;
    }
    if (is_long) {
        size_t i = 0;
        if (strtab + off >= size) {
            out[0] = 0;
            return;
        }
        while (strtab + off + i < size && buf[strtab + off + i] && i + 1 < outlen) {
            out[i] = (char)buf[strtab + off + i];
            i++;
        }
        out[i] = 0;
    } else {
        memcpy(out, field, 8);
        out[8] = 0;
    }
}

static int patch(const char *path)
{
    FILE *f;
    unsigned char *buf;
    long fsize;
    size_t size, sections, symtab, strtab, nsyms, i;
    unsigned nsec, optsize, renamed = 0;
    char (*seen)[64];
    size_t nseen = 0;

    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "qts_coffsym: cannot open %s\n", path);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsize < 20) {
        fclose(f);
        fprintf(stderr, "qts_coffsym: %s is too small\n", path);
        return 1;
    }
    size = (size_t)fsize;
    buf = malloc(size);
    if (!buf || fread(buf, 1, size, f) != size) {
        fclose(f);
        fprintf(stderr, "qts_coffsym: cannot read %s\n", path);
        return 1;
    }
    fclose(f);

    if (rd16(buf) != 0x8664) {
        fprintf(stderr, "qts_coffsym: %s is not an x86-64 COFF object\n", path);
        return 1;
    }
    nsec = rd16(buf + 2);
    symtab = rd32(buf + 8);
    nsyms = rd32(buf + 12);
    optsize = rd16(buf + 16);
    sections = 20 + optsize;
    strtab = symtab + nsyms * SYM_SIZE;
    if (sections + (size_t)nsec * SEC_SIZE > size || strtab > size) {
        fprintf(stderr, "qts_coffsym: %s is truncated\n", path);
        return 1;
    }
    seen = calloc(nsec + 1, sizeof *seen);
    if (!seen)
        return 1;

    for (i = 0; i < nsyms; i++) {
        unsigned char *sym = buf + symtab + i * SYM_SIZE;
        int secnum = (short)rd16(sym + 12);
        unsigned sclass = sym[16], naux = sym[17];
        char symname[64], secname[64];
        size_t k;
        int dup = 0;

        if (sclass == IMAGE_SYM_CLASS_STATIC && naux >= 1 && rd32(sym + 8) == 0 &&
            secnum > 0 && (unsigned)secnum <= nsec) {
            get_name(buf, size, strtab, sym, 0, symname, sizeof symname);
            get_name(buf, size, strtab, buf + sections + (size_t)(secnum - 1) * SEC_SIZE,
                     1, secname, sizeof secname);
            if (strcmp(symname, secname) == 0) {
                for (k = 0; k < nseen; k++) {
                    if (strcmp(seen[k], symname) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (dup) {
                    char newname[9];
                    snprintf(newname, sizeof newname, "$S%05d", secnum % 100000);
                    memcpy(sym, newname, 8);
                    renamed++;
                } else if (nseen <= nsec) {
                    strcpy(seen[nseen++], symname);
                }
            }
        }
        i += naux;
    }

    if (renamed) {
        f = fopen(path, "wb");
        if (!f || fwrite(buf, 1, size, f) != size) {
            fprintf(stderr, "qts_coffsym: cannot write %s\n", path);
            if (f)
                fclose(f);
            return 1;
        }
        fclose(f);
    }
    printf("%s: %u section symbols renamed\n", path, renamed);
    free(seen);
    free(buf);
    return 0;
}

int main(int argc, char **argv)
{
    int i, rc = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: qts_coffsym file.obj [file.obj ...]\n");
        return 2;
    }
    for (i = 1; i < argc; i++)
        rc |= patch(argv[i]);
    return rc;
}
