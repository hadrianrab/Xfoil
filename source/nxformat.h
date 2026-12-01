/* Leitura de contêineres NSP (PFS0) e XCI (HFS0) e de metadados CNMT.
 * Código puro, sem dependência de libnx, para poder ser testado no PC. */
#ifndef NXFORMAT_H
#define NXFORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define NXF_MAX_ENTRIES 1024
#define NXF_NAME_CAP 64

#define NXF_META_APPLICATION 0x80
#define NXF_META_PATCH 0x81
#define NXF_META_ADDON 0x82

#define NXF_PACKED_INFO_SIZE 0x38 /* hash(0x20) + NcmContentInfo(0x18) */
#define NXF_CONTENT_INFO_SIZE 0x18
#define NXF_CNMT_HEADER_SIZE 0x20

typedef struct {
    char name[NXF_NAME_CAP];
    uint64_t offset, size; /* absolutos dentro do arquivo */
} NxfEntry;

typedef struct {
    NxfEntry entries[NXF_MAX_ENTRIES];
    uint32_t count;
    bool xci;
    uint64_t file_size;
} NxfPackage;

typedef struct {
    uint64_t id, base_id;
    uint32_t version, ext_data_size;
    uint8_t type, attributes;
    uint16_t ext_size, content_count, meta_count;
} NxfCnmt;

/* Abre NSP ou XCI. Para XCI, lista os arquivos da partição "secure". */
bool nxf_open_package(FILE *file, NxfPackage *pkg, char *err, size_t errcap);

/* "<32 hex>.nca" ou "<32 hex>.cnmt.nca" */
bool nxf_content_id(const char *name, uint8_t id[16], bool *is_cnmt);

/* "<32 hex>.tik" ou "<32 hex>.cert"; devolve o rights id. */
bool nxf_ticket_name(const char *name, bool *is_cert, uint8_t rights_id[16]);

/* Interpreta o arquivo .cnmt (formato empacotado). Rejeita tipos que não
 * sejam jogo, update ou DLC. */
bool nxf_parse_cnmt(const uint8_t *data, size_t len, NxfCnmt *out);

/* Id (16 bytes) do i-ésimo NCA listado no CNMT. */
bool nxf_cnmt_content_id(const uint8_t *data, size_t len, const NxfCnmt *meta,
                         uint32_t index, uint8_t id[16]);

bool nxf_cnmt_optional_delta(const uint8_t *data, size_t len, const NxfCnmt *meta, uint32_t index);

/* Monta o blob que vai para ncmContentMetaDatabaseSet. Devolve o tamanho
 * ou 0 em caso de erro. */
size_t nxf_build_install_meta(const uint8_t *data, size_t len, const NxfCnmt *meta,
                              const uint8_t cnmt_nca_id[16], uint64_t cnmt_nca_size,
                              uint8_t *out, size_t cap);

#endif
