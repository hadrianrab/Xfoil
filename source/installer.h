/* Instalação de NSP/XCI dentro do Xfoil, usando os serviços ncm/ns/es do
 * próprio sistema (mesma abordagem de instaladores homebrew de código aberto). */
#ifndef INSTALLER_H
#define INSTALLER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INST_SPACE_MARGIN (64LL * 1024 * 1024)

typedef enum { INST_STORAGE_SD, INST_STORAGE_NAND } InstStorage;

typedef struct {
    bool xci;
    uint32_t nca_count, cnmt_count, ticket_count;
    uint64_t nca_bytes;
    uint64_t ticket_title_id; /* 0 quando o pacote não traz ticket */
} InstInfo;

typedef struct {
    uint64_t title_id;
    uint32_t version;
    uint8_t type; /* 0x80 jogo, 0x81 update, 0x82 DLC */
    uint32_t meta_count;
    bool already_installed;
} InstResult;

typedef void (*InstProgress)(const char *stage, const char *detail,
                             uint64_t done, uint64_t total, void *user);
typedef bool (*InstCancel)(void *user);

bool installer_init(void);
bool installer_has_version(uint64_t title_id, uint8_t type, uint32_t version);
void installer_exit(void);

/* Lê só a estrutura (sem instalar nada): formato, NCAs, tickets, tamanho. */
bool installer_inspect(const char *path, InstInfo *info, char *err, size_t errcap);

/* Espaço livre no destino. */
bool installer_free_space(InstStorage storage, int64_t *free_bytes);

/* Instala o pacote. Em qualquer falha ou cancelamento, desfaz o que foi
 * registrado por esta chamada. */
bool installer_install(const char *path, InstStorage storage, InstProgress progress,
                       InstCancel cancel, void *user, InstResult *result,
                       char *err, size_t errcap);

#endif
