#include "installer.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <switch.h>

#include "nxformat.h"
#include "ncz.h"
#include "switch_services.h"

#define IO_BUFFER (1024u * 1024u)
#define CNMT_LIMIT (1024u * 1024u)
#define TICKET_LIMIT (64u * 1024u)
#define MAX_META 32
#define CNMT_MOUNT "xfcnmt"

typedef struct {
    uint64_t content_size;
    uint8_t id[16];
    uint8_t *data;
    size_t length;
    NxfCnmt meta;
} MetaItem;

typedef struct {
    NcmContentStorage cs;
    NcmContentMetaDatabase db;
    bool cs_open, db_open;
    NcmStorageId storage_id;
    NcmContentId added[NXF_MAX_ENTRIES];
    uint32_t added_count;
    NcmContentMetaKey keys[MAX_META];
    uint32_t key_count, tickets_imported;
    uint64_t done, total;
    InstProgress progress;
    InstCancel cancel;
    void *user;
    char *err;
    size_t errcap;
} Ctx;

static bool services_ready;

bool installer_init(void)
{
    if (services_ready) return true;
    if (R_FAILED(ncmInitialize())) return false;
    if (R_FAILED(nsInitialize())) {
        ncmExit();
        return false;
    }
    if (R_FAILED(xfoilOpenInstallServices())) {
        nsExit();
        ncmExit();
        return false;
    }
    services_ready = true;
    return true;
}

void installer_exit(void)
{
    if (!services_ready) return;
    xfoilCloseInstallServices();
    nsExit();
    ncmExit();
    services_ready = false;
}

static void set_error(char *err, size_t cap, const char *what, Result rc)
{
    if (!err || !cap) return;
    if (rc) snprintf(err, cap, "%s (erro 0x%X)", what, (unsigned)rc);
    else snprintf(err, cap, "%s", what);
}

static bool fail(Ctx *c, const char *what, Result rc)
{
    set_error(c->err, c->errcap, what, rc);
    return false;
}

static void report(Ctx *c, const char *stage, const char *detail)
{
    if (c->progress) c->progress(stage, detail, c->done, c->total, c->user);
}

static NcmStorageId storage_id(InstStorage storage)
{
    return storage == INST_STORAGE_NAND ? NcmStorageId_BuiltInUser : NcmStorageId_SdCard;
}

bool installer_free_space(InstStorage storage, int64_t *free_bytes)
{
    NcmContentStorage cs;
    s64 free_space = 0;
    if (!services_ready || R_FAILED(ncmOpenContentStorage(&cs, storage_id(storage)))) return false;
    bool ok = R_SUCCEEDED(ncmContentStorageGetFreeSpaceSize(&cs, &free_space));
    ncmContentStorageClose(&cs);
    if (ok) *free_bytes = free_space;
    return ok;
}

static bool be_title_id(const uint8_t rights_id[16], uint64_t *title_id)
{
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) value = value << 8 | rights_id[i];
    *title_id = value;
    return value != 0;
}

static bool content_size(FILE *file, const NxfEntry *entry, uint64_t *size);

bool installer_inspect(const char *path, InstInfo *info, char *err, size_t errcap)
{
    memset(info, 0, sizeof *info);
    FILE *file = fopen(path, "rb");
    NxfPackage *pkg = calloc(1, sizeof *pkg);
    bool ok = false;
    if (!file || !pkg) {
        set_error(err, errcap, "Não foi possível abrir o arquivo baixado.", 0);
    } else if (nxf_open_package(file, pkg, err, errcap)) {
        info->xci = pkg->xci;
        for (uint32_t i = 0; i < pkg->count; ++i) {
            uint8_t id[16];
            bool flag;
            if (nxf_content_id(pkg->entries[i].name, id, &flag)) {
                ++info->nca_count;
                uint64_t size;
                if (!content_size(file, &pkg->entries[i], &size) || size > INT64_MAX - info->nca_bytes) {
                    set_error(err, errcap, "Tamanho do conteúdo inválido ou NCZ incompatível.", 0);
                    goto finish_inspection;
                }
                info->nca_bytes += size;
                if (flag) ++info->cnmt_count;
            } else if (nxf_ticket_name(pkg->entries[i].name, &flag, id) && !flag) {
                ++info->ticket_count;
                if (!info->ticket_title_id) be_title_id(id, &info->ticket_title_id);
            }
        }
        if (!info->cnmt_count) set_error(err, errcap, "Pacote sem CNMT: não é um título instalável.", 0);
        else ok = true;
    }
finish_inspection:
    if (file) fclose(file);
    free(pkg);
    return ok;
}

static bool rollback(Ctx *c)
{
    bool ok = true;
    if (c->db_open && c->key_count) {
        for (uint32_t i = c->key_count; i-- > 0;)
            if (R_FAILED(ncmContentMetaDatabaseRemove(&c->db, &c->keys[i]))) ok = false;
        if (R_FAILED(ncmContentMetaDatabaseCommit(&c->db))) ok = false;
    }
    if (!ok) return false;
    if (c->cs_open)
        for (uint32_t i = c->added_count; i-- > 0;)
            if (R_FAILED(ncmContentStorageDelete(&c->cs, &c->added[i]))) ok = false;
    return ok;
}
static bool write_nca(Ctx *c, FILE *file, const NxfEntry *entry, const uint8_t id[16],
                      uint8_t *buffer, NczReader *compressed, uint64_t size)
{
    NcmContentId content;
    NcmPlaceHolderId placeholder;
    memcpy(content.c, id, sizeof content.c);
    bool present = false;
    Result rc = ncmContentStorageHas(&c->cs, &present, &content);
    if (R_FAILED(rc)) return fail(c, "Falha ao consultar o conteúdo existente", rc);
    if (present) {
        s64 stored_size = 0;
        rc = ncmContentStorageGetSizeFromContentId(&c->cs, &stored_size, &content);
        if (R_FAILED(rc) || stored_size < 0 || (uint64_t)stored_size != size)
            return fail(c, "Conteúdo existente com tamanho incompatível", rc);
        c->done += size;
        report(c, "Copiando", entry->name);
        return true;
    }
    rc = ncmContentStorageGeneratePlaceHolderId(&c->cs, &placeholder);
    if (R_FAILED(rc)) return fail(c, "Falha ao reservar espaço de instalação", rc);
    rc = ncmContentStorageCreatePlaceHolder(&c->cs, &content, &placeholder, (s64)size);
    if (R_FAILED(rc)) return fail(c, "Falha ao criar o placeholder do NCA", rc);
    if (!compressed && fseeko(file, (off_t)entry->offset, SEEK_SET)) {
        ncmContentStorageDeletePlaceHolder(&c->cs, &placeholder);
        return fail(c, "Falha ao posicionar a leitura do pacote.", 0);
    }
    Sha256Context sha;
    sha256ContextCreate(&sha);
    for (uint64_t written = 0; written < size;) {
        uint64_t left = size - written;
        size_t want = left < IO_BUFFER ? (size_t)left : IO_BUFFER;
        if (c->cancel && c->cancel(c->user)) {
            ncmContentStorageDeletePlaceHolder(&c->cs, &placeholder);
            return fail(c, "Instalação cancelada.", 0);
        }
        if (compressed ? !ncz_read(compressed, buffer, want) : fread(buffer, 1, want, file) != want) {
            ncmContentStorageDeletePlaceHolder(&c->cs, &placeholder);
            return fail(c, "Falha de leitura no microSD durante a instalação.", 0);
        }
        sha256ContextUpdate(&sha, buffer, want);
        rc = ncmContentStorageWritePlaceHolder(&c->cs, &placeholder, written, buffer, want);
        if (R_FAILED(rc)) {
            ncmContentStorageDeletePlaceHolder(&c->cs, &placeholder);
            return fail(c, "Falha ao gravar no destino (espaço insuficiente?)", rc);
        }
        written += want;
        c->done += want;
        report(c, "Copiando", entry->name);
    }
    u8 digest[32];
    sha256ContextGetHash(&sha, digest);
    if ((compressed && !ncz_finish(compressed)) || memcmp(digest, id, 16)) {
        ncmContentStorageDeletePlaceHolder(&c->cs, &placeholder);
        return fail(c, "O hash de um NCA não confere com o nome: pacote corrompido.", 0);
    }
    rc = ncmContentStorageRegister(&c->cs, &content, &placeholder);
    if (R_FAILED(rc)) {
        ncmContentStorageDeletePlaceHolder(&c->cs, &placeholder);
        return fail(c, "Falha ao registrar o NCA", rc);
    }
    c->added[c->added_count++] = content;
    return true;
}

static bool is_ncz(const NxfEntry *entry)
{
    size_t len = strlen(entry->name);
    return len > 4 && !strcasecmp(entry->name + len - 4, ".ncz");
}

static bool content_size(FILE *file, const NxfEntry *entry, uint64_t *size)
{
    *size = entry->size;
    if (!is_ncz(entry)) return true;
    NczReader *reader = ncz_open(file, entry->offset, entry->size, size);
    bool ok = reader != NULL;
    ncz_close(reader);
    return ok;
}

static bool copy_nca(Ctx *c, FILE *file, const NxfEntry *entry, const uint8_t id[16], uint8_t *buffer)
{
    uint64_t size = entry->size;
    NczReader *reader = NULL;
    if (is_ncz(entry)) {
        reader = ncz_open(file, entry->offset, entry->size, &size);
        if (!reader) return fail(c, "NCZ inválido ou com parâmetros de compressão incompatíveis.", 0);
    }
    bool ok = write_nca(c, file, entry, id, buffer, reader, size);
    ncz_close(reader);
    return ok;
}
static bool read_cnmt(Ctx *c, const uint8_t id[16], uint8_t **data, size_t *length)
{
    NcmContentId content;
    char path[FS_MAX_PATH] = { 0 };
    memcpy(content.c, id, sizeof content.c);
    Result rc = ncmContentStorageGetPath(&c->cs, path, sizeof path, &content);
    if (R_FAILED(rc)) return fail(c, "Não foi possível localizar o CNMT instalado", rc);
    FsFileSystem fs;
    rc = fsOpenFileSystemWithId(&fs, 0, FsFileSystemType_ContentMeta, path, FsContentAttributes_All);
    if (R_FAILED(rc)) return fail(c, "Não foi possível abrir o CNMT", rc);
    if (fsdevMountDevice(CNMT_MOUNT, fs) < 0) {
        fsFsClose(&fs);
        return fail(c, "Não foi possível montar o CNMT.", 0);
    }
    char file_path[300] = "";
    DIR *dir = opendir(CNMT_MOUNT ":/");
    for (struct dirent *entry; dir && (entry = readdir(dir));) {
        size_t n = strlen(entry->d_name);
        if (n > 5 && !strcmp(entry->d_name + n - 5, ".cnmt")) {
            snprintf(file_path, sizeof file_path, CNMT_MOUNT ":/%s", entry->d_name);
            break;
        }
    }
    if (dir) closedir(dir);
    bool ok = false;
    FILE *file = file_path[0] ? fopen(file_path, "rb") : NULL;
    if (file) {
        if (!fseek(file, 0, SEEK_END)) {
            long size = ftell(file);
            if (size >= NXF_CNMT_HEADER_SIZE && size <= (long)CNMT_LIMIT && !fseek(file, 0, SEEK_SET)) {
                uint8_t *buffer = malloc((size_t)size);
                if (buffer && fread(buffer, 1, (size_t)size, file) == (size_t)size) {
                    *data = buffer;
                    *length = (size_t)size;
                    ok = true;
                } else {
                    free(buffer);
                }
            }
        }
        fclose(file);
    }
    fsdevUnmountDevice(CNMT_MOUNT);
    return ok ? true : fail(c, "CNMT ilegível dentro do pacote.", 0);
}

static bool find_installed_content(uint64_t id, uint8_t type, uint32_t version, bool allow_gamecard)
{
    if (!services_ready || !id) return false;
    uint64_t base_id = type == NXF_META_PATCH ? id & ~0x800ULL : id;
    NsApplicationContentMetaStatus entries[16];
    for (s32 offset = 0;;) {
        s32 count = 0;
        if (R_FAILED(nsListApplicationContentMetaStatus(base_id, offset, entries, 16, &count)) ||
            count <= 0 || count > 16) return false;
        for (s32 i = 0; i < count; ++i)
            if (entries[i].meta_type == type && entries[i].version >= version &&
                (entries[i].storageID == NcmStorageId_SdCard ||
                 entries[i].storageID == NcmStorageId_BuiltInUser ||
                 (allow_gamecard && entries[i].storageID == NcmStorageId_GameCard))) return true;
        if (count < 16 || offset > INT32_MAX - count) return false;
        offset += count;
    }
}

bool installer_has_version(uint64_t title_id, uint8_t type, uint32_t version)
{
    return (type == NXF_META_APPLICATION || type == NXF_META_PATCH) &&
           find_installed_content(title_id, type, version, false);
}
static bool import_tickets(Ctx *c, FILE *file, const NxfPackage *pkg)
{
    for (uint32_t i = 0; i < pkg->count; ++i) {
        uint8_t rights[16], other[16];
        bool is_cert;
        if (!nxf_ticket_name(pkg->entries[i].name, &is_cert, rights) || is_cert) continue;
        const NxfEntry *ticket = &pkg->entries[i], *cert = NULL;
        for (uint32_t j = 0; j < pkg->count && !cert; ++j)
            if (nxf_ticket_name(pkg->entries[j].name, &is_cert, other) && is_cert &&
                !memcmp(rights, other, sizeof rights))
                cert = &pkg->entries[j];
        if (!cert) return fail(c, "Ticket sem certificado correspondente no pacote.", 0);
        if (!ticket->size || ticket->size > TICKET_LIMIT || !cert->size || cert->size > TICKET_LIMIT)
            return fail(c, "Ticket ou certificado com tamanho inválido.", 0);
        uint8_t *tik = malloc((size_t)ticket->size), *crt = malloc((size_t)cert->size);
        bool ok = tik && crt && !fseeko(file, (off_t)ticket->offset, SEEK_SET) &&
                  fread(tik, 1, (size_t)ticket->size, file) == (size_t)ticket->size &&
                  !fseeko(file, (off_t)cert->offset, SEEK_SET) &&
                  fread(crt, 1, (size_t)cert->size, file) == (size_t)cert->size;
        Result rc = ok ? xfoilImportTicket(tik, (size_t)ticket->size, crt, (size_t)cert->size) : 0;

        free(tik);
        free(crt);
        if (!ok) return fail(c, "Falha ao ler o ticket do pacote.", 0);
        if (R_FAILED(rc)) return fail(c, "O sistema recusou o ticket", rc);
        ++c->tickets_imported;
    }
    return true;
}

static bool run_install(Ctx *c, FILE *file, NxfPackage *pkg, MetaItem *metas,
                        uint8_t *buffer, InstStorage storage, InstResult *result)
{
    if (!nxf_open_package(file, pkg, c->err, c->errcap)) return false;
    uint32_t cnmts = 0;
    for (uint32_t i = 0; i < pkg->count; ++i) {
        uint8_t id[16];
        bool is_cnmt;
        if (!nxf_content_id(pkg->entries[i].name, id, &is_cnmt)) continue;
        uint64_t size;
        if (!content_size(file, &pkg->entries[i], &size) || size > INT64_MAX - INST_SPACE_MARGIN - c->total)
            return fail(c, "Tamanho do conteúdo inválido ou NCZ incompatível.", 0);
        c->total += size;
        if (!is_cnmt) continue;
        if (cnmts >= MAX_META) return fail(c, "Pacote com CNMTs demais.", 0);
        metas[cnmts].content_size = size;
        memcpy(metas[cnmts].id, id, sizeof id);
        ++cnmts;
    }
    if (!cnmts) return fail(c, "Pacote sem CNMT: não é um título instalável.", 0);

    c->storage_id = storage_id(storage);
    Result rc = ncmOpenContentStorage(&c->cs, c->storage_id);
    if (R_FAILED(rc)) return fail(c, "Não foi possível abrir o armazenamento de destino", rc);
    c->cs_open = true;
    rc = ncmOpenContentMetaDatabase(&c->db, c->storage_id);
    if (R_FAILED(rc)) return fail(c, "Não foi possível abrir o banco de metadados", rc);
    c->db_open = true;
    s64 free_space = 0;
    if (R_SUCCEEDED(ncmContentStorageGetFreeSpaceSize(&c->cs, &free_space)) &&
        (s64)c->total + INST_SPACE_MARGIN > free_space)
        return fail(c, "Espaço insuficiente no destino escolhido.", 0);

    for (uint32_t i = 0; i < pkg->count; ++i) { /* 1. conteúdo (NCAs) */
        uint8_t id[16];
        bool is_cnmt;
        if (nxf_content_id(pkg->entries[i].name, id, &is_cnmt) &&
            !copy_nca(c, file, &pkg->entries[i], id, buffer))
            return false;
    }
    report(c, "Verificando", "Metadados do pacote");
    for (uint32_t i = 0; i < cnmts; ++i) { /* 2. metadados */
        MetaItem *item = &metas[i];
        if (!read_cnmt(c, item->id, &item->data, &item->length)) return false;
        if (!nxf_parse_cnmt(item->data, item->length, &item->meta))
            return fail(c, "CNMT inválido ou de tipo não suportado (só jogo, update e DLC).", 0);
        for (uint32_t k = 0; k < item->meta.content_count; ++k) {
            if (nxf_cnmt_optional_delta(item->data, item->length, &item->meta, k)) continue;
            uint8_t id[16];
            NcmContentId content;
            bool present = false;
            if (!nxf_cnmt_content_id(item->data, item->length, &item->meta, k, id))
                return fail(c, "CNMT com lista de conteúdos truncada.", 0);
            memcpy(content.c, id, sizeof content.c);
            rc = ncmContentStorageHas(&c->cs, &present, &content);
            if (R_FAILED(rc)) return fail(c, "Falha ao consultar o NCA no destino", rc);
            if (!present) {
                char id_hex[33], message[120];
                for (size_t byte = 0; byte < sizeof id; ++byte)
                    snprintf(id_hex + byte * 2, 3, "%02x", id[byte]);
                snprintf(message, sizeof message, "Pacote incompleto: falta o NCA %s citado no CNMT.", id_hex);
                return fail(c, message, 0);
            }
        }
    }
    for (uint32_t i = 0; i < cnmts; ++i) { /* 3. update/DLC exigem a base */
        const NxfCnmt *meta = &metas[i].meta;
        if (meta->type == NXF_META_APPLICATION) continue;
        bool in_package = false;
        for (uint32_t k = 0; k < cnmts; ++k)
            if (metas[k].meta.type == NXF_META_APPLICATION && metas[k].meta.id == meta->base_id)
                in_package = true;
        if (!in_package && !find_installed_content(meta->base_id, NXF_META_APPLICATION, 0, true))
            return fail(c, "A base deste update/DLC não está instalada. Instale a base primeiro.", 0);
    }
    result->title_id = metas[0].meta.id;
    result->version = metas[0].meta.version;
    result->type = metas[0].meta.type;
    result->meta_count = cnmts;
    bool already_installed = true;
    for (uint32_t i = 0; i < cnmts; ++i) {
        const NxfCnmt *meta = &metas[i].meta;
        if (!installer_has_version(meta->id, meta->type, meta->version)) already_installed = false;
    }
    if (already_installed) {
        if (!rollback(c)) return fail(c, "Título já instalado. A limpeza temporária falhou.", 0);
        c->added_count = 0;
        result->already_installed = true;
        return true;
    }
    static const uint8_t order[] = { NXF_META_APPLICATION, NXF_META_PATCH, NXF_META_ADDON };
    XfoilStorageRecord records[MAX_META];
    u64 base = metas[0].meta.base_id;
    size_t records_count = 0;
    for (size_t o = 0; o < sizeof order; ++o) {
        for (uint32_t i = 0; i < cnmts; ++i) {
            MetaItem *item = &metas[i];
            if (item->meta.type != order[o]) continue;
            if (item->meta.base_id != base)
                return fail(c, "O pacote contém jogos independentes. Instale-os separadamente.", 0);
            NcmContentMetaKey key = { .id = item->meta.id, .version = item->meta.version,
                                      .type = item->meta.type, .install_type = 0 };
            records[records_count++] = (XfoilStorageRecord){ .key = key, .storage_id = c->storage_id };
            bool exists = false;
            rc = ncmContentMetaDatabaseHas(&c->db, &exists, &key);
            if (R_FAILED(rc)) return fail(c, "Falha ao consultar os metadados existentes", rc);
            if (exists) continue;
            uint8_t blob[8 + 0x400 + NXF_CONTENT_INFO_SIZE * 1025 + 0x10 * 64 + 0x4000];
            size_t size = nxf_build_install_meta(item->data, item->length, &item->meta, item->id,
                                                 item->content_size, blob, sizeof blob);
            if (!size) return fail(c, "Metadados grandes demais.", 0);
            rc = ncmContentMetaDatabaseSet(&c->db, &key, blob, size);
            if (R_FAILED(rc)) return fail(c, "Falha ao gravar os metadados do título", rc);
            c->keys[c->key_count++] = key;
        }
    }
    if (c->cancel && c->cancel(c->user)) return fail(c, "Instalação cancelada.", 0);
    report(c, "Registrando", "Tickets");
    if (!import_tickets(c, file, pkg)) return false;
    rc = ncmContentMetaDatabaseCommit(&c->db);
    if (R_FAILED(rc)) return fail(c, "Falha ao confirmar os metadados", rc);
    report(c, "Registrando", "Título no menu HOME");
    rc = xfoilPushRecord(base, records, records_count);
    if (R_FAILED(rc)) return fail(c, "Falha ao registrar o título no menu HOME", rc);
    return true;
}

bool installer_install(const char *path, InstStorage storage, InstProgress progress,
                       InstCancel cancel, void *user, InstResult *result,
                       char *err, size_t errcap)
{
    memset(result, 0, sizeof *result);
    if (!services_ready) {
        set_error(err, errcap, "Serviços de instalação indisponíveis neste ambiente.", 0);
        return false;
    }
    Ctx *c = calloc(1, sizeof *c);
    NxfPackage *pkg = calloc(1, sizeof *pkg);
    MetaItem *metas = calloc(MAX_META, sizeof *metas);
    uint8_t *buffer = malloc(IO_BUFFER);
    FILE *file = fopen(path, "rb");
    bool ok = false;
    if (!c || !pkg || !metas || !buffer || !file) {
        set_error(err, errcap, "Sem memória ou arquivo ilegível para iniciar a instalação.", 0);
    } else {
        c->progress = progress;
        c->cancel = cancel;
        c->user = user;
        c->err = err;
        c->errcap = errcap;
        ok = run_install(c, file, pkg, metas, buffer, storage, result);
        if (!ok) {
            bool reverted = rollback(c);
            if (err && errcap && (!reverted || c->tickets_imported)) {
                char cause[85];
                snprintf(cause, sizeof cause, "%s", err);
                snprintf(err, errcap, "%s %s", cause, reverted ?
                         "Tickets aceitos podem permanecer." : "A reversão ficou incompleta.");
            }
        }
    }
    if (metas)
        for (uint32_t i = 0; i < MAX_META; ++i) free(metas[i].data);
    if (c && c->db_open) ncmContentMetaDatabaseClose(&c->db);
    if (c && c->cs_open) ncmContentStorageClose(&c->cs);
    if (file) fclose(file);
    free(buffer);
    free(metas);
    free(pkg);
    free(c);
    return ok;
}
