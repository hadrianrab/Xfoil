#include "switch_services.h"
#include <zstd.h>
/* Executa o installer.c real contra um backend ncm/ns/es falso em memória. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>
#include "../source/installer.h"
#include "../source/nxformat.h"

static int checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { \
    fprintf(stderr, "FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

/* ---------- SHA-256 mínimo ---------- */
typedef struct { uint32_t h[8]; uint8_t buf[64]; uint64_t len; size_t fill; } Sha;
static const uint32_t K[64] = {
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
#define ROR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))
static void block(Sha *s, const uint8_t *p)
{
    uint32_t w[64], a[8];
    for (int i = 0; i < 16; ++i) w[i] = (uint32_t)p[i*4] << 24 | p[i*4+1] << 16 | p[i*4+2] << 8 | p[i*4+3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = ROR(w[i-15],7) ^ ROR(w[i-15],18) ^ (w[i-15] >> 3), s1 = ROR(w[i-2],17) ^ ROR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    memcpy(a, s->h, sizeof a);
    for (int i = 0; i < 64; ++i) {
        uint32_t t1 = a[7] + (ROR(a[4],6) ^ ROR(a[4],11) ^ ROR(a[4],25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
        uint32_t t2 = (ROR(a[0],2) ^ ROR(a[0],13) ^ ROR(a[0],22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
        memmove(a + 1, a, 7 * sizeof *a); a[4] += t1; a[0] = t1 + t2;
    }
    for (int i = 0; i < 8; ++i) s->h[i] += a[i];
}
static void sha_init(Sha *s)
{
    static const uint32_t iv[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    memcpy(s->h, iv, sizeof iv); s->len = 0; s->fill = 0;
}
static void sha_update(Sha *s, const uint8_t *d, size_t n)
{
    s->len += n;
    while (n--) { s->buf[s->fill++] = *d++; if (s->fill == 64) { block(s, s->buf); s->fill = 0; } }
}
static void sha_final(Sha *s, uint8_t out[32])
{
    uint64_t bits = s->len * 8; uint8_t pad = 0x80;
    sha_update(s, &pad, 1); pad = 0;
    while (s->fill != 56) sha_update(s, &pad, 1);
    for (int i = 7; i >= 0; --i) { uint8_t b = (uint8_t)(bits >> (8 * i)); sha_update(s, &b, 1); }
    for (int i = 0; i < 8; ++i) { out[i*4] = s->h[i] >> 24; out[i*4+1] = s->h[i] >> 16; out[i*4+2] = s->h[i] >> 8; out[i*4+3] = s->h[i]; }
}

void sha256ContextCreate(Sha256Context *c) { sha_init((Sha *)c->opaque); }
void sha256ContextUpdate(Sha256Context *c, const void *d, size_t n) { sha_update((Sha *)c->opaque, d, n); }
void sha256ContextGetHash(Sha256Context *c, void *out) { sha_final((Sha *)c->opaque, out); }

/* ---------- backend falso ---------- */
#define FAKE_DIR "/tmp/xfoil-fakecnmt"
#define MAX_REC 64
typedef struct { uint8_t id[16]; uint8_t *data; size_t size; } Held;
static Held stored[64]; static int stored_count;
static Held holders[16]; static bool holder_live[16]; static int holder_next;
static NcmContentMetaKey db_keys[16]; static int db_count;
typedef struct { u64 base; XfoilStorageRecord rec[MAX_REC]; int n; } App;
static App apps[8]; static int app_count;
static int tickets_imported, push_calls;
static s64 free_space;
static bool ticket_fails;
static int cancel_after, cancel_calls;
static struct { uint8_t id[16]; uint8_t *data; size_t len; } payloads[16]; static int payload_count;
static char current_cnmt_path[64];

static void hex(const uint8_t *id, char out[33]) { for (int i = 0; i < 16; ++i) sprintf(out + i * 2, "%02x", id[i]); }
static void reset(void)
{
    for (int i = 0; i < stored_count; ++i) free(stored[i].data);
    for (int i = 0; i < 16; ++i) { free(holders[i].data); holders[i].data = NULL; holder_live[i] = false; }
    for (int i = 0; i < payload_count; ++i) { free(payloads[i].data); payloads[i].data = NULL; }
    memset(apps, 0, sizeof apps);
    stored_count = db_count = app_count = tickets_imported = push_calls = payload_count = 0;
    free_space = 100ll << 30; ticket_fails = false; cancel_after = -1; cancel_calls = 0; holder_next = 0;
}
Result ncmInitialize(void) { return 0; } void ncmExit(void) {}
Result nsInitialize(void) { return 0; } void nsExit(void) {}
Result xfoilOpenInstallServices(void) { return 0; } void xfoilCloseInstallServices(void) {}
Result ncmOpenContentStorage(NcmContentStorage *cs, NcmStorageId id) { (void)cs; (void)id; return 0; }
void ncmContentStorageClose(NcmContentStorage *cs) { (void)cs; }
Result ncmOpenContentMetaDatabase(NcmContentMetaDatabase *db, NcmStorageId id) { (void)db; (void)id; return 0; }
void ncmContentMetaDatabaseClose(NcmContentMetaDatabase *db) { (void)db; }
Result ncmContentStorageGetFreeSpaceSize(NcmContentStorage *cs, s64 *out) { (void)cs; *out = free_space; return 0; }
static int find_stored(const uint8_t *id) { for (int i = 0; i < stored_count; ++i) if (!memcmp(stored[i].id, id, 16)) return i; return -1; }
Result ncmContentStorageHas(NcmContentStorage *cs, bool *out, const NcmContentId *c) { (void)cs; *out = find_stored(c->c) >= 0; return 0; }
Result ncmContentStorageGeneratePlaceHolderId(NcmContentStorage *cs, NcmPlaceHolderId *out)
{ (void)cs; memset(out, 0, sizeof *out); out->uuid[0] = (u8)holder_next++; return 0; }
Result ncmContentStorageDeletePlaceHolder(NcmContentStorage *cs, const NcmPlaceHolderId *p)
{ (void)cs; free(holders[p->uuid[0]].data); holders[p->uuid[0]].data = NULL; holder_live[p->uuid[0]] = false; return 0; }
Result ncmContentStorageCreatePlaceHolder(NcmContentStorage *cs, const NcmContentId *c, const NcmPlaceHolderId *p, s64 size)
{
    (void)cs; Held *h = &holders[p->uuid[0]]; memcpy(h->id, c->c, 16);
    h->data = calloc(1, (size_t)size); h->size = (size_t)size; holder_live[p->uuid[0]] = true; return 0;
}
Result ncmContentStorageWritePlaceHolder(NcmContentStorage *cs, const NcmPlaceHolderId *p, u64 off, const void *d, size_t n)
{ (void)cs; Held *h = &holders[p->uuid[0]]; if (off + n > h->size) return 1; memcpy(h->data + off, d, n); return 0; }
Result ncmContentStorageRegister(NcmContentStorage *cs, const NcmContentId *c, const NcmPlaceHolderId *p)
{
    (void)cs; Held *h = &holders[p->uuid[0]]; if (find_stored(c->c) >= 0) return 2;
    stored[stored_count] = *h; h->data = NULL; holder_live[p->uuid[0]] = false; ++stored_count; return 0;
}
Result ncmContentStorageDelete(NcmContentStorage *cs, const NcmContentId *c)
{
    (void)cs; int i = find_stored(c->c); if (i < 0) return 3;
    free(stored[i].data); stored[i] = stored[--stored_count]; return 0;
}
Result ncmContentStorageGetSizeFromContentId(NcmContentStorage *cs, s64 *out, const NcmContentId *id)
{
    (void)cs;
    int i = find_stored(id->c);
    if (i < 0) return 3;
    *out = (s64)stored[i].size;
    return 0;
}
Result ncmContentStorageGetPath(NcmContentStorage *cs, char *out, size_t cap, const NcmContentId *c)
{ (void)cs; char h[33]; hex(c->c, h); snprintf(out, cap, "fake:%s", h); return 0; }
Result ncmContentMetaDatabaseSet(NcmContentMetaDatabase *db, const NcmContentMetaKey *k, const void *d, u64 n)
{ (void)db; (void)d; (void)n; db_keys[db_count++] = *k; return 0; }
Result ncmContentMetaDatabaseRemove(NcmContentMetaDatabase *db, const NcmContentMetaKey *k)
{
    (void)db; for (int i = 0; i < db_count; ++i)
        if (db_keys[i].id == k->id && db_keys[i].type == k->type && db_keys[i].version == k->version) { db_keys[i] = db_keys[--db_count]; return 0; }
    return 4;
}
Result ncmContentMetaDatabaseCommit(NcmContentMetaDatabase *db) { (void)db; return 0; }
Result ncmContentMetaDatabaseHas(NcmContentMetaDatabase *db, bool *exists, const NcmContentMetaKey *key)
{
    (void)db;
    *exists = false;
    for (int i = 0; i < db_count; ++i)
        if (db_keys[i].id == key->id && db_keys[i].type == key->type &&
            db_keys[i].version == key->version) *exists = true;
    return 0;
}
Result nsListApplicationContentMetaStatus(u64 app, s32 offset, NsApplicationContentMetaStatus *out,
                                          s32 count, s32 *outc)
{
    *outc = 0;
    for (int i = 0; i < app_count; ++i) if (apps[i].base == app) {
        for (int j = offset; j < apps[i].n && *outc < count; ++j) {
            XfoilStorageRecord r = apps[i].rec[j];
            out[(*outc)++] = (NsApplicationContentMetaStatus){
                .meta_type = r.key.type, .storageID = r.storage_id,
                .version = r.key.version, .application_id = r.key.id };
        }
        return 0;
    }
    return 5;
}
Result xfoilPushRecord(u64 app, const XfoilStorageRecord *r, size_t count)
{
    ++push_calls;
    App *a = NULL;
    for (int i = 0; i < app_count; ++i) if (apps[i].base == app) a = &apps[i];
    if (!a) { a = &apps[app_count++]; a->base = app; }
    for (size_t i = 0; i < count; ++i) {
        int j = 0;
        while (j < a->n && (a->rec[j].key.id != r[i].key.id || a->rec[j].key.type != r[i].key.type))
            ++j;
        if (j == a->n) ++a->n;
        a->rec[j] = r[i];
    }
    return 0;
}
Result xfoilImportTicket(const void *t, size_t ts, const void *c, size_t cs) { (void)t; (void)c; if (!ts || !cs) return 6; if (ticket_fails) return 7; ++tickets_imported; return 0; }
Result fsOpenFileSystemWithId(FsFileSystem *out, u64 id, FsFileSystemType t, const char *p, FsContentAttributes a)
{
    (void)out; (void)id; (void)t; (void)a; snprintf(current_cnmt_path, sizeof current_cnmt_path, "%s", p); return 0;
}
void fsFsClose(FsFileSystem *fs) { (void)fs; }
int fsdevMountDevice(const char *name, FsFileSystem fs)
{
    (void)name; (void)fs; char want[33];
    for (int i = 0; i < payload_count; ++i) {
        hex(payloads[i].id, want);
        if (!strcmp(current_cnmt_path + 5, want)) {
            mkdir(FAKE_DIR, 0777);
            system("rm -f " FAKE_DIR "/*.cnmt");
            FILE *f = fopen(FAKE_DIR "/Application_fake.cnmt", "wb");
            fwrite(payloads[i].data, 1, payloads[i].len, f); fclose(f); return 0;
        }
    }
    return -1;
}
int fsdevUnmountDevice(const char *name) { (void)name; return 0; }

/* ---------- construção de pacotes ---------- */
static void p32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static void p64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
typedef struct { char name[80]; uint8_t *data; size_t size; } PFile;
static void name_nca(PFile *f, const uint8_t *data, size_t size, const char *suffix, uint8_t id[16])
{
    Sha s; uint8_t d[32]; sha_init(&s); sha_update(&s, data, size); sha_final(&s, d);
    memcpy(id, d, 16); char h[33]; hex(id, h); snprintf(f->name, sizeof f->name, "%s%s", h, suffix);
    f->data = malloc(size); memcpy(f->data, data, size); f->size = size;
}
static size_t build_fs(uint8_t *out, bool hfs0, PFile *files, unsigned n)
{
    size_t esz = hfs0 ? 0x40 : 0x18, strtab = 0, data = 0, name_off = 0;
    for (unsigned i = 0; i < n; ++i) strtab += strlen(files[i].name) + 1;
    size_t header = 16 + n * esz + strtab; memset(out, 0, header);
    memcpy(out, hfs0 ? "HFS0" : "PFS0", 4); p32(out + 4, n); p32(out + 8, (uint32_t)strtab);
    for (unsigned i = 0; i < n; ++i) {
        uint8_t *e = out + 16 + i * esz; p64(e, data); p64(e + 8, files[i].size); p32(e + 16, (uint32_t)name_off);
        strcpy((char *)out + 16 + n * esz + name_off, files[i].name); name_off += strlen(files[i].name) + 1;
        memcpy(out + header + data, files[i].data, files[i].size); data += files[i].size;
    }
    return header + data;
}
static void write_file(const char *path, const uint8_t *d, size_t n, size_t pad_front)
{
    FILE *f = fopen(path, "wb"); for (size_t i = 0; i < pad_front; ++i) fputc(0, f); fwrite(d, 1, n, f); fclose(f);
}
typedef struct { uint64_t id; uint8_t type; uint32_t version; bool tickets, xci, drop_last_nca, corrupt_nca, ghost_content, nsz, ghost_delta; } Spec;

static void compress_nca(PFile *entry)
{
    const size_t header = 0x4000;
    size_t body = entry->size - header;
    size_t data_offset = header + 16 + 64;
    size_t bound = ZSTD_compressBound(body);
    uint8_t *output = calloc(1, data_offset + bound);
    CHECK(output);
    memcpy(output, entry->data, header);
    memcpy(output + header, "NCZSECTN", 8);
    p64(output + header + 8, 1);
    p64(output + header + 16, header);
    p64(output + header + 24, body);
    p64(output + header + 32, 1);
    size_t stored = ZSTD_compress(output + data_offset, bound, entry->data + header, body, 3);
    CHECK(!ZSTD_isError(stored));
    free(entry->data);
    entry->data = output;
    entry->size = data_offset + stored;
    strcpy(entry->name + 32, ".ncz");
}
/* Gera um pacote com 2 NCAs de conteúdo + CNMT NCA; registra o payload do CNMT para o fs falso. */
static void make_package(const char *path, const Spec *sp)
{
    static uint8_t blob[1 << 16], pkg[1 << 18], seed[2][0x4800];
    PFile files[8]; unsigned n = 0; uint8_t ids[3][16], cnmt_id[16];
    uint8_t salt = (uint8_t)((sp->id >> 8) ^ (sp->id >> 16) ^ sp->version ^ (sp->version >> 8) ^ (sp->version >> 16) ^ sp->type);
    size_t nca_size = sp->nsz ? sizeof seed[0] : 2500;
    for (int i = 0; i < 2; ++i) {
        for (size_t k = 0; k < sizeof seed[i]; ++k) seed[i][k] = (uint8_t)(k * 7 + i * 13 + salt);
        name_nca(&files[n++], seed[i], nca_size + (sp->nsz ? 0 : i * 100), ".nca", ids[i]);
        if (sp->nsz) compress_nca(&files[n - 1]);
    }
    uint8_t cnmt[0x400]; memset(cnmt, 0, sizeof cnmt);
    uint16_t contents = (uint16_t)(sp->ghost_content ? 3 : 2), ext = 0x10;
    p64(cnmt, sp->id); p32(cnmt + 8, sp->version); cnmt[12] = sp->type;
    cnmt[14] = ext; cnmt[16] = (uint8_t)contents; cnmt[20] = 0;
    if (sp->type == NXF_META_PATCH) p64(cnmt + 0x20, sp->id & ~0x800ull);
    size_t o = 0x20 + ext;
    for (int i = 0; i < contents; ++i) {
        uint8_t ghost[16]; memset(ghost, 0xEE, 16);
        memcpy(cnmt + o + 0x20, i < 2 ? ids[i] : ghost, 16); p32(cnmt + o + 0x30, (uint32_t)nca_size + (sp->nsz ? 0 : i * 100));
        if (i == 2 && sp->ghost_delta) cnmt[o + 0x36] = 6;
        o += 0x38;
    }
    size_t cnmt_len = o + 0x20;
    uint8_t cnmt_nca[600]; for (size_t k = 0; k < sizeof cnmt_nca; ++k) cnmt_nca[k] = (uint8_t)(k + salt);
    name_nca(&files[n++], cnmt_nca, sizeof cnmt_nca, ".cnmt.nca", cnmt_id);
    payloads[payload_count].data = malloc(cnmt_len); memcpy(payloads[payload_count].data, cnmt, cnmt_len);
    payloads[payload_count].len = cnmt_len; memcpy(payloads[payload_count].id, cnmt_id, 16); ++payload_count;
    if (sp->tickets) {
        uint8_t rights[16] = {0}; memcpy(rights, (uint8_t[]){0x01,0x00,0xAA,0xAA,0,0,0xA0,0x00}, 8);
        char h[33]; hex(rights, h);
        memset(blob, 0x42, 0x2C0); PFile *t = &files[n++]; snprintf(t->name, sizeof t->name, "%s.tik", h);
        t->data = malloc(0x2C0); memcpy(t->data, blob, 0x2C0); t->size = 0x2C0;
        PFile *c = &files[n++]; snprintf(c->name, sizeof c->name, "%s.cert", h); c->data = malloc(0x700); memset(c->data, 0x43, 0x700); c->size = 0x700;
    }
    if (sp->corrupt_nca) files[0].data[100] ^= 0xFF;
    if (sp->drop_last_nca) { free(files[1].data); files[1] = files[--n]; }
    if (!sp->xci) {
        size_t size = build_fs(pkg, false, files, n); write_file(path, pkg, size, 0);
    } else {
        static uint8_t secure[1 << 17], root[1 << 17]; PFile parts[2] = { {"update", NULL, 0}, {"secure", secure, 0} };
        uint8_t empty[1] = {0}; parts[0].data = empty;
        parts[1].size = build_fs(secure, true, files, n);
        size_t rsize = build_fs(root, true, parts, 2);
        static uint8_t xci[1 << 18]; memset(xci, 0, sizeof xci); memcpy(xci + 0x100, "HEAD", 4); p64(xci + 0x138, 0xF000);
        memcpy(xci + 0xF000, root, rsize); write_file(path, xci, 0xF000 + rsize, 0);
    }
    for (unsigned i = 0; i < n; ++i) free(files[i].data);
}

static int progress_calls; static uint64_t last_done, last_total;
static void on_progress(const char *stage, const char *detail, uint64_t done, uint64_t total, void *u)
{ (void)stage; (void)detail; (void)u; ++progress_calls; last_done = done; last_total = total; }
static bool on_cancel(void *u) { (void)u; return cancel_after >= 0 && cancel_calls++ >= cancel_after; }

static bool run(const char *path, const char *expect_err, InstResult *res)
{
    char err[200] = ""; progress_calls = 0;
    bool ok = installer_install(path, INST_STORAGE_SD, on_progress, on_cancel, NULL, res, err, sizeof err);
    if (expect_err) { if (ok || !strstr(err, expect_err)) fprintf(stderr, "esperado erro '%s', obtido ok=%d err='%s'\n", expect_err, ok, err); CHECK(!ok && strstr(err, expect_err)); }
    else if (!ok) fprintf(stderr, "erro inesperado: %s\n", err);
    return ok;
}

int main(void)
{
    const char *path = "/tmp/xfoil-test.pkg"; InstResult res; InstInfo info; char err[200];
    CHECK(installer_init());
    const uint64_t app = 0x0100AAAA0000A000ull;

    /* 1. NSP de jogo com ticket: caminho feliz */
    reset(); make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, true, false });
    CHECK(installer_inspect(path, &info, err, sizeof err) && !info.xci && info.nca_count == 3 && info.cnmt_count == 1 && info.ticket_count == 1 && info.ticket_title_id == app);
    CHECK(run(path, NULL, &res));
    CHECK(stored_count == 3 && db_count == 1 && tickets_imported == 1 && push_calls == 1);
    CHECK(res.title_id == app && res.type == NXF_META_APPLICATION && last_done == last_total && last_total == 2500 + 2600 + 600);
    CHECK(apps[0].base == app && apps[0].n == 1 && apps[0].rec[0].key.id == app);

    /* 2. update sem base: recusa e não deixa nada para trás */
    reset(); make_package(path, &(Spec){ app | 0x800, NXF_META_PATCH, 0x10000, false, false });
    CHECK(!run(path, "base", &res)); CHECK(stored_count == 0 && db_count == 0 && push_calls == 0);

    /* 3. base e depois update (update substitui o registro do mesmo tipo) */
    reset(); make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, false }); CHECK(run(path, NULL, &res));
    make_package(path, &(Spec){ app | 0x800, NXF_META_PATCH, 0x10000, false, false }); CHECK(run(path, NULL, &res));
    CHECK(res.type == NXF_META_PATCH && apps[0].n == 2 && stored_count == 6 && db_count == 2);
    make_package(path, &(Spec){ app | 0x800, NXF_META_PATCH, 0x20000, false, false }); CHECK(run(path, NULL, &res));
    CHECK(apps[0].n == 2 && db_count == 3);

    make_package(path, &(Spec){ .id = app | 0x800, .type = NXF_META_PATCH,
                                .version = 0x30000, .ghost_content = true, .ghost_delta = true, .nsz = true });
    CHECK(run(path, NULL, &res) && res.version == 0x30000);
    make_package(path, &(Spec){ .id = app | 0x800, .type = NXF_META_PATCH,
                                .version = 0x40000, .ghost_content = true });
    CHECK(!run(path, "incompleto", &res));
    /* 4. NCA corrompido: hash não confere, rollback total */
    reset(); make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, true, false, false, true }); CHECK(!run(path, "corrompido", &res));
    CHECK(stored_count == 0 && db_count == 0 && tickets_imported == 0);

    /* 5. CNMT cita um NCA que não está no pacote */
    reset(); make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, false, false, false, true }); CHECK(!run(path, "incompleto", &res));
    CHECK(stored_count == 0 && db_count == 0);

    /* 6. pacote sem um dos NCAs e espaço insuficiente */
    reset(); free_space = 1000; make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, false }); CHECK(!run(path, "Espaço", &res)); CHECK(stored_count == 0);

    /* 7. cancelamento no meio da cópia */
    reset(); cancel_after = 1; make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, false }); CHECK(!run(path, "cancelada", &res));
    CHECK(stored_count == 0 && db_count == 0 && push_calls == 0);
    for (int i = 0; i < 16; ++i) CHECK(!holder_live[i]);

    /* 8. XCI (sem tickets) */
    reset(); make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, true }); CHECK(installer_inspect(path, &info, err, sizeof err) && info.xci);
    CHECK(run(path, NULL, &res)); CHECK(stored_count == 3 && tickets_imported == 0 && db_count == 1);

    /* 9. sistema recusa o ticket: rollback */
    reset(); ticket_fails = true; make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, true, false }); CHECK(!run(path, "ticket", &res));
    CHECK(stored_count == 0 && db_count == 0 && push_calls == 0);

    /* 10. reinstalar o mesmo pacote reaproveita o conteúdo já presente */
    reset(); make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, false }); CHECK(run(path, NULL, &res));
    make_package(path, &(Spec){ app, NXF_META_APPLICATION, 0, false, false }); CHECK(run(path, NULL, &res)); CHECK(stored_count == 3 && res.already_installed && push_calls == 1);
    CHECK(installer_has_version(app, NXF_META_APPLICATION, 0));
    CHECK(!installer_has_version(app, NXF_META_APPLICATION, 1));
    CHECK(!installer_has_version(app | 0x800, NXF_META_PATCH, 0));

    reset();
    make_package(path, &(Spec){ .id = app, .type = NXF_META_APPLICATION, .nsz = true });
    CHECK(installer_inspect(path, &info, err, sizeof err) && info.nca_bytes == 2 * 0x4800 + 600);
    CHECK(run(path, NULL, &res));
    CHECK(stored_count == 3 && db_count == 1 && last_done == info.nca_bytes);
    /* 11. arquivo que não é pacote */
    write_file(path, (const uint8_t *)"nada", 4, 0); CHECK(!installer_inspect(path, &info, err, sizeof err));
    CHECK(!installer_inspect("/tmp/nao-existe.nsp", &info, err, sizeof err));
    reset();
    printf("OK: %d verificações do instalador passaram\n", checks);
    return 0;
}
