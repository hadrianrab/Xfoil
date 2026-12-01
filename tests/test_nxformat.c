#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/nxformat.h"

static int checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { \
    fprintf(stderr, "FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

static void p32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void p64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

typedef struct { const char *name; const uint8_t *data; size_t size; } File;

/* Monta PFS0 ou HFS0 em memória. */
static size_t build_fs(uint8_t *out, bool hfs0, const File *files, unsigned n)
{
    size_t esz = hfs0 ? 0x40 : 0x18, strtab = 0;
    for (unsigned i = 0; i < n; ++i) strtab += strlen(files[i].name) + 1;
    size_t header = 16 + n * esz + strtab, data = 0, name_off = 0;
    memset(out, 0, header);
    memcpy(out, hfs0 ? "HFS0" : "PFS0", 4);
    p32(out + 4, n);
    p32(out + 8, (uint32_t)strtab);
    for (unsigned i = 0; i < n; ++i) {
        uint8_t *e = out + 16 + i * esz;
        p64(e, data);
        p64(e + 8, files[i].size);
        p32(e + 16, (uint32_t)name_off);
        strcpy((char *)out + 16 + n * esz + name_off, files[i].name);
        name_off += strlen(files[i].name) + 1;
        memcpy(out + header + data, files[i].data, files[i].size);
        data += files[i].size;
    }
    return header + data;
}

static FILE *to_file(const uint8_t *data, size_t size)
{
    FILE *f = tmpfile();
    CHECK(f && fwrite(data, 1, size, f) == size);
    rewind(f);
    return f;
}

/* CNMT sintético: tipo, ext header de tamanho ext, n conteúdos. */
static size_t build_cnmt(uint8_t *out, uint64_t id, uint8_t type, uint16_t ext,
                         uint16_t contents, uint32_t ext_data)
{
    memset(out, 0, 0x2000);
    p64(out, id);
    p32(out + 8, 0x10000);
    out[12] = type;
    p16(out + 14, ext);
    p16(out + 16, contents);
    p16(out + 18, 0);
    out[20] = 1;
    uint8_t *h = out + 0x20;
    if (type == NXF_META_APPLICATION) p64(h, id + 0x800);
    if (type == NXF_META_PATCH) { p64(h, id & ~0x800ull); p32(h + 0xC, ext_data); }
    if (type == NXF_META_ADDON) p64(h, (id & ~0xFFFull) - 0x1000);
    size_t o = 0x20 + ext;
    for (unsigned i = 0; i < contents; ++i) {
        memset(out + o, 0xA0 + i, 0x20);              /* hash */
        memset(out + o + 0x20, 0x10 * (i + 1), 16);   /* content id */
        p32(out + o + 0x30, 1000 + i);                /* size */
        out[o + 0x37] = 1;                            /* type */
        o += 0x38;
    }
    for (uint32_t i = 0; i < ext_data; ++i) out[o + i] = (uint8_t)(0x55 + i);
    o += ext_data + 0x20;
    return o;
}

static void test_nsp(void)
{
    static uint8_t blob[4096], nsp[8192];
    memset(blob, 7, sizeof blob);
    const char *nca = "0123456789abcdef0123456789ABCDEF.nca";
    const char *cnmt = "fedcba9876543210fedcba9876543210.cnmt.nca";
    const char *tik = "01000000000000000000000000000001.tik";
    File files[] = { { nca, blob, 300 }, { cnmt, blob, 100 }, { tik, blob, 0x2C0 },
                     { "readme.txt", blob, 5 } };
    size_t size = build_fs(nsp, false, files, 4);
    FILE *f = to_file(nsp, size);
    static NxfPackage pkg;
    char err[128] = "";
    CHECK(nxf_open_package(f, &pkg, err, sizeof err));
    CHECK(!pkg.xci && pkg.count == 4);
    CHECK(pkg.entries[0].size == 300 && !strcmp(pkg.entries[1].name, cnmt));
    uint8_t id[16];
    bool is_cnmt = true;
    CHECK(nxf_content_id(nca, id, &is_cnmt) && !is_cnmt && id[0] == 0x01 && id[15] == 0xEF);
    CHECK(nxf_content_id(cnmt, id, &is_cnmt) && is_cnmt);
    CHECK(!nxf_content_id("readme.txt", id, &is_cnmt));
    CHECK(!nxf_content_id("0123456789abcdef0123456789ABCDEG.nca", id, &is_cnmt));
    bool cert;
    CHECK(nxf_ticket_name(tik, &cert, id) && !cert && id[0] == 1);
    CHECK(!nxf_ticket_name(nca, &cert, id));
    /* dados do primeiro arquivo realmente lidos do offset certo */
    uint8_t probe;
    fseeko(f, (off_t)pkg.entries[0].offset, SEEK_SET);
    CHECK(fread(&probe, 1, 1, f) == 1 && probe == 7);
    fclose(f);

    /* truncado: entrada passa do fim do arquivo */
    f = to_file(nsp, size - 100);
    CHECK(!nxf_open_package(f, &pkg, err, sizeof err));
    fclose(f);
    /* magic inválido */
    nsp[0] = 'X';
    f = to_file(nsp, size);
    CHECK(!nxf_open_package(f, &pkg, err, sizeof err));
    fclose(f);
    nsp[0] = 'P';
    /* nome sem terminador / contagem absurda */
    p32(nsp + 4, 100000);
    f = to_file(nsp, size);
    CHECK(!nxf_open_package(f, &pkg, err, sizeof err));
    fclose(f);
}

static void test_xci(uint64_t root_field)
{
    static uint8_t blob[4096], secure[4096], root[8192], xci[0x20000];
    memset(blob, 9, sizeof blob);
    const char *nca = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.nca";
    const char *cnmt = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.cnmt.nca";
    File inner[] = { { nca, blob, 500 }, { cnmt, blob, 200 } };
    size_t secure_size = build_fs(secure, true, inner, 2);
    static const uint8_t empty[1] = { 0 };
    File parts[] = { { "update", empty, 0 }, { "normal", empty, 0 }, { "secure", secure, secure_size } };
    size_t root_size = build_fs(root, true, parts, 3);
    memset(xci, 0, sizeof xci);
    memcpy(xci + 0x100, "HEAD", 4);
    p64(xci + root_field, 0xF000);
    memcpy(xci + 0xF000, root, root_size);
    FILE *f = to_file(xci, 0xF000 + root_size);
    static NxfPackage pkg;
    char err[128];
    CHECK(nxf_open_package(f, &pkg, err, sizeof err));
    CHECK(pkg.xci && pkg.count == 2 && !strcmp(pkg.entries[0].name, nca) && pkg.entries[0].size == 500);
    uint8_t probe;
    fseeko(f, (off_t)pkg.entries[1].offset, SEEK_SET);
    CHECK(fread(&probe, 1, 1, f) == 1 && probe == 9);
    fclose(f);

    /* XCI sem "secure" */
    File no_secure[] = { { "update", empty, 0 }, { "normal", empty, 0 } };
    root_size = build_fs(root, true, no_secure, 2);
    memcpy(xci + 0xF000, root, root_size);
    f = to_file(xci, 0xF000 + root_size);
    CHECK(!nxf_open_package(f, &pkg, err, sizeof err));
    fclose(f);
}

static void test_cnmt(void)
{
    static uint8_t cnmt[0x2000], out[0x1000];
    uint8_t cnmt_id[16];
    memset(cnmt_id, 0xCC, sizeof cnmt_id);
    NxfCnmt m;

    size_t len = build_cnmt(cnmt, 0x0100AAAA0000A000ull, NXF_META_APPLICATION, 0x10, 3, 0);
    CHECK(nxf_parse_cnmt(cnmt, len, &m));
    CHECK(m.type == NXF_META_APPLICATION && m.base_id == m.id && m.content_count == 3);
    uint8_t id[16];
    CHECK(nxf_cnmt_content_id(cnmt, len, &m, 1, id) && id[0] == 0x20 && id[15] == 0x20);
    CHECK(!nxf_cnmt_content_id(cnmt, len, &m, 3, id));
    size_t n = nxf_build_install_meta(cnmt, len, &m, cnmt_id, 0x123456, out, sizeof out);
    CHECK(n == 8 + 0x10 + 4 * 0x18);
    CHECK(out[0] == 0x10 && out[2] == 4 && out[4] == 0 && out[6] == 1);
    CHECK(!memcmp(out + 8 + 0x10, cnmt_id, 16));
    CHECK(out[8 + 0x10 + 16] == 0x56 && out[8 + 0x10 + 17] == 0x34 && out[8 + 0x10 + 18] == 0x12);
    CHECK(out[8 + 0x10 + 0x18] == 0x10);          /* primeiro conteúdo logo após o CNMT */
    CHECK(out[8 + 0x10 + 0x18 + 0x17] == 1);      /* tipo preservado */

    len = build_cnmt(cnmt, 0x0100AAAA0000A800ull, NXF_META_PATCH, 0x18, 2, 0x30);
    CHECK(nxf_parse_cnmt(cnmt, len, &m));
    CHECK(m.base_id == 0x0100AAAA0000A000ull && m.ext_data_size == 0x30);
    n = nxf_build_install_meta(cnmt, len, &m, cnmt_id, 10, out, sizeof out);
    CHECK(n == 8 + 0x18 + 3 * 0x18 + 0x30 && out[n - 0x30] == 0x55);

    len = build_cnmt(cnmt, 0x0100AAAA0000B001ull, NXF_META_ADDON, 0x10, 1, 0);
    CHECK(nxf_parse_cnmt(cnmt, len, &m) && m.base_id == 0x0100AAAA0000A000ull);

    /* tipos de sistema/delta são recusados */
    len = build_cnmt(cnmt, 1, 0x03, 0x10, 1, 0);
    CHECK(!nxf_parse_cnmt(cnmt, len, &m));
    len = build_cnmt(cnmt, 1, 0x83, 0x10, 1, 0);
    CHECK(!nxf_parse_cnmt(cnmt, len, &m));
    /* truncado e sem conteúdo */
    len = build_cnmt(cnmt, 0x0100AAAA0000A000ull, NXF_META_APPLICATION, 0x10, 3, 0);
    CHECK(!nxf_parse_cnmt(cnmt, 0x20 + 0x10 + 0x38, &m));
    CHECK(!nxf_parse_cnmt(cnmt, 10, &m));
    len = build_cnmt(cnmt, 0x0100AAAA0000A000ull, NXF_META_APPLICATION, 0x10, 0, 0);
    CHECK(!nxf_parse_cnmt(cnmt, len, &m));
    /* buffer de saída pequeno demais */
    len = build_cnmt(cnmt, 0x0100AAAA0000A000ull, NXF_META_APPLICATION, 0x10, 3, 0);
    CHECK(nxf_parse_cnmt(cnmt, len, &m));
    CHECK(nxf_build_install_meta(cnmt, len, &m, cnmt_id, 1, out, 20) == 0);
}

int main(void)
{
    test_nsp();
    test_xci(0x138);
    test_xci(0x130);
    test_cnmt();
    printf("OK: %d verificações passaram\n", checks);
    return 0;
}
