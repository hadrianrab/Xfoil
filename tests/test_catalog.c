#include <assert.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "installer.h"

#define DATA "/tmp/xfoil-catalog-test-does-not-exist"
#define NcmContentMetaType_Application 0x80
#define NcmContentMetaType_Patch 0x81

typedef struct {
    char title[97], game[97], file[97], install_group[65], install_role[12], hash[65];
    bool md5, update, addon, version_known;
    uint64_t title_id;
    uint32_t version;
    size_t update_index;
    char match_name[97];
} Item;

static Item fixtures[] = {
    { .title = "1-2-Switch.nsp", .game = "1-2-Switch", .file = "base.nsp" },
    { .title = "1-2 Switch [UPD[", .game = "1-2 Switch [UPD[", .file = "patch.nsp" },
    { .title = "Game [01006F900BF8E000][v0]", .file = "game.nsp" },
    { .title = "Game [01006F900BF8E800][v65536]", .file = "old.nsp" },
    { .title = "Game [01006F900BF8E800][v131072]", .file = "new.nsp" },
    { .title = "Game [010077700BF8E800][v196608]", .file = "unrelated.nsp" },
    { .title = "Game [DLC]", .file = "dlc.nsp" },
    { .title = "Patch Quest", .file = "patch-quest.nsp" }
};
static Item *items = fixtures;
static size_t count = sizeof fixtures / sizeof fixtures[0];
static bool installer_ready = true, include_update, base_installed, update_installed;
static const Item *pending_packages[2];
static char status[160];

static bool title_package(const char *path) { return strstr(path, ".nsp") != NULL; }
bool installer_has_version(uint64_t id, uint8_t type, uint32_t version)
{
    if (type == NcmContentMetaType_Application) return id == 0x01006F900BF8E000ULL && base_installed;
    return id == 0x01006F900BF8E800ULL && version == 131072 && update_installed;
}
static bool enough_space = true;
static bool preflight_download(const Item *const *packages, size_t count)
{
    assert(packages[0] && count > 0 && count <= 2);
    return enough_space;
}
static size_t downloads;
static bool download(const Item *item) { assert(item); ++downloads; return true; }
#include "../source/catalog_updates.inc"

int main(void)
{
    (void)remember_installed;
    link_catalog_updates();
    assert(!items[0].update && items[1].update && items[0].update_index == 1);
    assert(items[2].version_known && !items[2].update);
    assert(items[2].update_index == 4 && items[3].update && items[5].update);
    assert(items[6].addon && !items[7].update);
    enough_space = false;
    assert(!download_selected(&items[2]) && downloads == 0);
    enough_space = true;
    assert(download_selected(&items[2]) && downloads == 1 && pending_packages[0] == &items[2]);
    include_update = true;
    assert(download_selected(&items[2]) && downloads == 3 && pending_packages[1] == &items[4]);
    base_installed = true;
    assert(download_selected(&items[2]) && downloads == 4 && pending_packages[0] == &items[4]);
    update_installed = true;
    assert(!download_selected(&items[2]) && downloads == 4);
    puts("OK: vínculo de bases e updates, opção de instalação e conteúdo existente");
    return 0;
}
