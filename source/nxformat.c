#include "nxformat.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>

static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static uint32_t r32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t r64(const uint8_t *p) { return (uint64_t)r32(p) | (uint64_t)r32(p + 4) << 32; }

static void w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void fail(char *err, size_t cap, const char *message)
{
    if (err && cap) snprintf(err, cap, "%s", message);
}

static bool read_at(FILE *file, uint64_t offset, void *buffer, size_t size)
{
    return fseeko(file, (off_t)offset, SEEK_SET) == 0 && fread(buffer, 1, size, file) == size;
}

static bool inside(uint64_t file_size, uint64_t offset, uint64_t size)
{
    return offset <= file_size && size <= file_size - offset;
}

static bool parse_fs(FILE *file, uint64_t file_size, uint64_t base, bool hfs0,
                     NxfEntry *out, uint32_t *out_count, uint32_t cap, char *err, size_t errcap)
{
    uint8_t head[16];
    if (!inside(file_size, base, sizeof head) || !read_at(file, base, head, sizeof head) ||
        memcmp(head, hfs0 ? "HFS0" : "PFS0", 4)) {
        fail(err, errcap, hfs0 ? "Cabeçalho HFS0 inválido." : "Cabeçalho PFS0 inválido.");
        return false;
    }
    uint32_t files = r32(head + 4), strtab = r32(head + 8);
    size_t entry_size = hfs0 ? 0x40 : 0x18;
    if (!files || files > cap || strtab > (1u << 20)) {
        fail(err, errcap, "Tabela de arquivos do pacote fora dos limites.");
        return false;
    }
    size_t table = (size_t)files * entry_size, total = table + strtab;
    if (!inside(file_size, base + sizeof head, total)) {
        fail(err, errcap, "Cabeçalho do pacote maior que o arquivo.");
        return false;
    }
    uint8_t *buffer = malloc(total);
    if (!buffer) {
        fail(err, errcap, "Sem memória para ler o cabeçalho do pacote.");
        return false;
    }
    if (!read_at(file, base + sizeof head, buffer, total)) {
        free(buffer);
        fail(err, errcap, "Falha ao ler o cabeçalho do pacote.");
        return false;
    }
    uint64_t data = base + sizeof head + total;
    bool ok = true;
    for (uint32_t i = 0; ok && i < files; ++i) {
        const uint8_t *entry = buffer + (size_t)i * entry_size;
        uint64_t offset = r64(entry), size = r64(entry + 8);
        uint32_t name_offset = r32(entry + 16);
        const char *name = (const char *)buffer + table + name_offset;
        if (name_offset >= strtab || !memchr(name, 0, strtab - name_offset) ||
            strlen(name) >= NXF_NAME_CAP || strchr(name, '/') || strchr(name, '\\') ||
            offset > UINT64_MAX - data || !inside(file_size, data + offset, size)) {
            fail(err, errcap, "Entrada do pacote inválida ou fora do arquivo.");
            ok = false;
            break;
        }
        snprintf(out[i].name, NXF_NAME_CAP, "%s", name);
        out[i].offset = data + offset;
        out[i].size = size;
    }
    free(buffer);
    if (ok) *out_count = files;
    return ok;
}

bool nxf_open_package(FILE *file, NxfPackage *pkg, char *err, size_t errcap)
{
    memset(pkg, 0, sizeof *pkg);
    if (fseeko(file, 0, SEEK_END)) {
        fail(err, errcap, "Não foi possível medir o arquivo.");
        return false;
    }
    off_t end = ftello(file);
    if (end < 0x200) {
        fail(err, errcap, "Arquivo pequeno demais para ser NSP ou XCI.");
        return false;
    }
    pkg->file_size = (uint64_t)end;
    uint8_t magic[4];
    if (!read_at(file, 0, magic, sizeof magic)) {
        fail(err, errcap, "Falha ao ler o arquivo.");
        return false;
    }
    if (!memcmp(magic, "PFS0", 4))
        return parse_fs(file, pkg->file_size, 0, false, pkg->entries, &pkg->count,
                        NXF_MAX_ENTRIES, err, errcap);
    if (read_at(file, 0x100, magic, sizeof magic) && !memcmp(magic, "HEAD", 4)) {
        pkg->xci = true;
        /* A posição do HFS0 raiz fica em 0x138 (ou 0x130, conforme a fonte);
         * aceita o primeiro candidato que realmente aponta para "HFS0". */
        static const uint64_t fields[] = { 0x138, 0x130 };
        uint64_t root = 0;
        for (size_t i = 0; i < sizeof fields / sizeof *fields && !root; ++i) {
            uint8_t raw[8], probe[4];
            uint64_t candidate;
            if (!read_at(file, fields[i], raw, sizeof raw)) continue;
            candidate = r64(raw);
            if (candidate >= 0x200 && inside(pkg->file_size, candidate, 16) &&
                read_at(file, candidate, probe, sizeof probe) && !memcmp(probe, "HFS0", 4))
                root = candidate;
        }
        if (!root) {
            fail(err, errcap, "XCI sem partição raiz HFS0 localizável.");
            return false;
        }
        NxfEntry *partitions = calloc(16, sizeof *partitions);
        if (!partitions) {
            fail(err, errcap, "Sem memória para ler o XCI.");
            return false;
        }
        uint32_t partition_count = 0;
        bool ok = parse_fs(file, pkg->file_size, root, true, partitions, &partition_count,
                           16, err, errcap);
        const NxfEntry *secure = NULL;
        for (uint32_t i = 0; ok && i < partition_count; ++i)
            if (!strcmp(partitions[i].name, "secure")) secure = &partitions[i];
        if (ok && !secure) {
            fail(err, errcap, "XCI sem a partição \"secure\".");
            ok = false;
        }
        if (ok)
            ok = parse_fs(file, secure->offset + secure->size, secure->offset, true, pkg->entries,
                          &pkg->count, NXF_MAX_ENTRIES, err, errcap);
        free(partitions);
        return ok;
    }
    fail(err, errcap, "Formato não reconhecido (esperado NSP ou XCI).");
    return false;
}

static bool hex_bytes(const char *text, uint8_t *out, size_t bytes)
{
    for (size_t i = 0; i < bytes * 2; ++i)
        if (!isxdigit((unsigned char)text[i])) return false;
    for (size_t i = 0; i < bytes; ++i) {
        unsigned value;
        char pair[3] = { text[i * 2], text[i * 2 + 1], 0 };
        value = (unsigned)strtoul(pair, NULL, 16);
        out[i] = (uint8_t)value;
    }
    return true;
}

bool nxf_content_id(const char *name, uint8_t id[16], bool *is_cnmt)
{
    if (strlen(name) < 36 || !hex_bytes(name, id, 16)) return false;
    const char *rest = name + 32;
    if (!strcasecmp(rest, ".nca") || !strcasecmp(rest, ".ncz")) *is_cnmt = false;
    else if (!strcasecmp(rest, ".cnmt.nca") || !strcasecmp(rest, ".cnmt.ncz")) *is_cnmt = true;
    else return false;
    return true;
}

bool nxf_ticket_name(const char *name, bool *is_cert, uint8_t rights_id[16])
{
    if (strlen(name) < 36 || !hex_bytes(name, rights_id, 16)) return false;
    const char *rest = name + 32;
    if (!strcasecmp(rest, ".tik")) *is_cert = false;
    else if (!strcasecmp(rest, ".cert")) *is_cert = true;
    else return false;
    return true;
}

bool nxf_parse_cnmt(const uint8_t *data, size_t len, NxfCnmt *out)
{
    memset(out, 0, sizeof *out);
    if (len < NXF_CNMT_HEADER_SIZE) return false;
    out->id = r64(data);
    out->version = r32(data + 8);
    out->type = data[12];
    out->ext_size = r16(data + 14);
    out->content_count = r16(data + 16);
    out->meta_count = r16(data + 18);
    out->attributes = data[20];
    if (out->type != NXF_META_APPLICATION && out->type != NXF_META_PATCH &&
        out->type != NXF_META_ADDON) return false;
    size_t ext = out->ext_size;
    if (ext > len - NXF_CNMT_HEADER_SIZE) return false;
    const uint8_t *header = data + NXF_CNMT_HEADER_SIZE;
    if (out->type == NXF_META_APPLICATION) {
        out->base_id = out->id;
    } else if (out->type == NXF_META_PATCH) {
        if (ext < 0x10) return false;
        out->base_id = r64(header);
        out->ext_data_size = ext >= 0x18 ? r32(header + 0xC) : 0;
    } else {
        if (ext < 0x8) return false;
        out->base_id = r64(header);
    }
    size_t records = (size_t)out->content_count * NXF_PACKED_INFO_SIZE +
                     (size_t)out->meta_count * 0x10 + out->ext_data_size;
    if (!out->content_count || records > len - NXF_CNMT_HEADER_SIZE - ext) return false;
    return true;
}

bool nxf_cnmt_content_id(const uint8_t *data, size_t len, const NxfCnmt *meta,
                         uint32_t index, uint8_t id[16])
{
    if (index >= meta->content_count) return false;
    size_t offset = NXF_CNMT_HEADER_SIZE + meta->ext_size + (size_t)index * NXF_PACKED_INFO_SIZE + 0x20;
    if (offset + 16 > len) return false;
    memcpy(id, data + offset, 16);
    return true;
}

bool nxf_cnmt_optional_delta(const uint8_t *data, size_t len, const NxfCnmt *meta, uint32_t index)
{
    if (meta->type != NXF_META_PATCH || index >= meta->content_count) return false;
    size_t offset = NXF_CNMT_HEADER_SIZE + meta->ext_size + (size_t)index * NXF_PACKED_INFO_SIZE;
    const size_t content_type = 0x20 + 0x16;
    return offset + content_type < len && data[offset + content_type] == 6;
}
size_t nxf_build_install_meta(const uint8_t *data, size_t len, const NxfCnmt *meta,
                              const uint8_t cnmt_nca_id[16], uint64_t cnmt_nca_size,
                              uint8_t *out, size_t cap)
{
    size_t ext = meta->ext_size, records = NXF_CNMT_HEADER_SIZE + ext;
    size_t meta_infos = (size_t)meta->meta_count * 0x10;
    uint32_t included = meta->content_count;
    for (uint32_t i = 0; i < meta->content_count; ++i)
        if (nxf_cnmt_optional_delta(data, len, meta, i)) --included;
    if (!included || included >= UINT16_MAX) return 0;
    size_t need = 8 + ext + NXF_CONTENT_INFO_SIZE +
                  (size_t)included * NXF_CONTENT_INFO_SIZE + meta_infos +
                  meta->ext_data_size;
    size_t info_offset = records + (size_t)meta->content_count * NXF_PACKED_INFO_SIZE;
    if (cnmt_nca_size >= (1ULL << 40) || need > cap || info_offset + meta_infos + meta->ext_data_size > len) return 0;
    size_t o = 0;
    w16(out, meta->ext_size);
    w16(out + 2, (uint16_t)(included + 1)); /* +1: o próprio NCA do CNMT */
    w16(out + 4, meta->meta_count);
    out[6] = meta->attributes;
    out[7] = 0;
    o = 8;
    memcpy(out + o, data + NXF_CNMT_HEADER_SIZE, ext);
    o += ext;
    memcpy(out + o, cnmt_nca_id, 16);
    for (int i = 0; i < 5; ++i) out[o + 16 + i] = (uint8_t)(cnmt_nca_size >> (8 * i));
    out[o + 21] = 0; /* atributos */
    out[o + 22] = 0; /* NcmContentType_Meta */
    out[o + 23] = 0; /* id_offset */
    o += NXF_CONTENT_INFO_SIZE;
    for (uint32_t i = 0; i < meta->content_count; ++i) {
        if (nxf_cnmt_optional_delta(data, len, meta, i)) continue;
        memcpy(out + o, data + records + (size_t)i * NXF_PACKED_INFO_SIZE + 0x20,
               NXF_CONTENT_INFO_SIZE);
        o += NXF_CONTENT_INFO_SIZE;
    }
    memcpy(out + o, data + info_offset, meta_infos + meta->ext_data_size);
    o += meta_infos + meta->ext_data_size;
    return o;
}
