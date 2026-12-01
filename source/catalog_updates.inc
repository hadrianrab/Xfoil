static bool token(const char *text, const char *word)
{
    size_t n = strlen(word);
    return !strncasecmp(text, word, n) && !isalnum((unsigned char)text[n]);
}

static bool version_marker(const char *p)
{
    return (*p == 'v' || *p == 'V') && isdigit((unsigned char)p[1]);
}

static bool update_marker(const char *p)
{
    return token(p, "upd") || token(p, "update") || token(p, "patch");
}

static void inspect_label(Item *item, const char *label)
{
    for (const char *p = label; *p; ++p) {
        if (p != label && isalnum((unsigned char)p[-1])) continue;
        if (p > label && update_marker(p)) {
            const char *end = p + strcspn(p, " .[]()");
            if (p[-1] == '[' || p[-1] == '(' || p[-1] == '-' || !*end || *end == '.')
                item->update = true;
        }
        if (token(p, "dlc") || token(p, "aoc")) item->addon = true;
        if (!item->version_known && version_marker(p)) {
            char *end;
            unsigned long long version = strtoull(p + 1, &end, 10);
            if (!isalnum((unsigned char)*end) && version <= UINT32_MAX) {
                item->version_known = true;
                item->version = (uint32_t)version;
            }
        }
        if (!item->title_id && !strncasecmp(p, "0100", 4) &&
            strspn(p, "0123456789abcdefABCDEF") == 16)
            item->title_id = strtoull(p, NULL, 16);
    }
}

static void catalog_identity(Item *item)
{
    const char *label = item->game[0] ? item->game : item->title;
    if (!item->game[0]) {
        const char *prefix = strstr(label, " · ");
        if (prefix) label = prefix + strlen(" · ");
    }
    inspect_label(item, label);
    inspect_label(item, item->title);
    inspect_label(item, item->file);
    unsigned suffix = (unsigned)(item->title_id & 0xFFF);
    if (item->title_id && suffix != 0 && suffix != 0x800) item->addon = true;
    if (suffix == 0x800 || (item->version_known && item->version)) item->update = true;
    if (!strcmp(item->install_role, "update")) item->update = true;
    else if (!strcmp(item->install_role, "base")) item->update = false;

    size_t n = 0;
    for (const char *p = label; *p && n < sizeof item->match_name - 1; ++p) {
        const char *marker = (*p == '[' || *p == '(') ? p + 1 : p;
        if (n && (marker != p || !isalnum((unsigned char)p[-1])) &&
            (update_marker(marker) || token(marker, "dlc") || token(marker, "aoc") || version_marker(marker) || !strncasecmp(marker, "0100", 4)))
            break;
        if (*p == '.' && (token(p + 1, "nsp") || token(p + 1, "xci") || token(p + 1, "nsz")))
            break;
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c >= 128) item->match_name[n++] = (char)tolower(c);
    }
    item->match_name[n] = 0;
}

static unsigned pairing_score(const Item *base, const Item *update)
{
    if (base->install_group[0] && update->install_group[0])
        return !strcmp(base->install_group, update->install_group) ? 3 : 0;
    if (base->title_id && update->title_id)
        return base->title_id == (update->title_id & ~0x800ULL) ? 2 : 0;
    return base->match_name[0] && !strcmp(base->match_name, update->match_name) ? 1 : 0;
}

typedef struct {
    char key[98];
    size_t item;
} UpdateKey;

static int compare_update_key(const void *left, const void *right)
{
    const UpdateKey *a = left, *b = right;
    int key = strcmp(a->key, b->key);
    return key ? key : (a->item > b->item) - (a->item < b->item);
}

static bool update_key(const Item *item, unsigned kind, char key[98])
{
    if (kind == 3 && item->install_group[0])
        snprintf(key, 98, "G%s", item->install_group);
    else if (kind == 2 && item->title_id)
        snprintf(key, 98, "I%016llx", (unsigned long long)(item->title_id & ~0x800ULL));
    else if (kind == 1 && item->match_name[0])
        snprintf(key, 98, "N%s", item->match_name);
    else return false;
    return true;
}

static size_t select_update(const Item *base, const UpdateKey *keys, size_t length)
{
    for (unsigned kind = 3; kind; --kind) {
        char key[98];
        if (!update_key(base, kind, key)) continue;
        size_t low = 0, high = length;
        while (low < high) {
            size_t middle = low + (high - low) / 2;
            if (strcmp(keys[middle].key, key) < 0) low = middle + 1;
            else high = middle;
        }
        size_t selected = SIZE_MAX;
        uint64_t matched_id = 0;
        for (; low < length && !strcmp(keys[low].key, key); ++low) {
            const Item *update = &items[keys[low].item];
            if (pairing_score(base, update) != kind) continue;
            if (kind == 1 && update->title_id) {
                uint64_t id = update->title_id & ~0x800ULL;
                if (matched_id && matched_id != id) return SIZE_MAX;
                matched_id = id;
            }
            if (selected == SIZE_MAX || (update->version_known &&
                 (!items[selected].version_known || update->version > items[selected].version)))
                selected = keys[low].item;
        }
        if (selected != SIZE_MAX) return selected;
    }
    return SIZE_MAX;
}

static void link_catalog_updates(void)
{
    size_t updates = 0;
    for (size_t i = 0; i < count; ++i) {
        items[i].update_index = SIZE_MAX;
        catalog_identity(&items[i]);
        if (items[i].update && !items[i].addon && title_package(items[i].file)) ++updates;
    }
    if (!updates) return;
    UpdateKey *keys = updates <= SIZE_MAX / (3 * sizeof *keys) ?
                      malloc(updates * 3 * sizeof *keys) : NULL;
    if (!keys) {
        snprintf(status, sizeof status, "Memória insuficiente para vincular updates.");
        return;
    }
    size_t length = 0;
    for (size_t i = 0; i < count; ++i) {
        const Item *item = &items[i];
        if (!item->update || item->addon || !title_package(item->file)) continue;
        for (unsigned kind = 1; kind <= 3; ++kind)
            if (update_key(item, kind, keys[length].key)) keys[length++].item = i;
    }
    qsort(keys, length, sizeof *keys, compare_update_key);
    for (size_t i = 0; i < count; ++i) {
        Item *base = &items[i];
        if (!base->update && !base->addon && title_package(base->file))
            base->update_index = select_update(base, keys, length);
    }
    free(keys);
}
static bool find_download_pair(const Item *item, const Item **base, const Item **update)
{
    *base = item;
    *update = NULL;
    if (!item || item->update_index >= count) return false;
    *update = &items[item->update_index];
    return true;
}

static bool belongs_dlc(const Item *base, const Item *addon)
{
    if (!addon->addon || !title_package(addon->file)) return false;
    if (base->title_id && addon->title_id)
        return addon->title_id >= 0x1000 && ((addon->title_id & ~0xFFFULL) - 0x1000) == base->title_id;
    return base->match_name[0] && !strcmp(base->match_name, addon->match_name);
}
static void receipt_path(const Item *item, char path[160])
{
    snprintf(path, 160, DATA "/installed/%s-%s.txt", item->md5 ? "md5" : "sha256", item->hash);
}

static bool item_installed(const Item *item)
{
    if (!installer_ready || !title_package(item->file)) return false;
    char path[160];
    receipt_path(item, path);
    FILE *receipt = fopen(path, "r");
    if (receipt) {
        unsigned long long id;
        unsigned type, version;
        int fields = fscanf(receipt, "%16llx %u %u", &id, &type, &version);
        fclose(receipt);
        if (fields == 3 && id && (type == NcmContentMetaType_Application || type == NcmContentMetaType_Patch))
            return installer_has_version(id, (uint8_t)type, version);
    }
    if (!item->title_id || item->addon || (item->update && !item->version_known)) return false;
    uint64_t id = item->update ? item->title_id | 0x800ULL : item->title_id;
    return installer_has_version(id, item->update ? NcmContentMetaType_Patch :
                                 NcmContentMetaType_Application, item->version);
}

static void remember_installed(const Item *item, const InstResult *result)
{
    if (result->meta_count != 1) return;
    char path[160], temp[165];
    receipt_path(item, path);
    snprintf(temp, sizeof temp, "%s.tmp", path);
    FILE *file = fopen(temp, "w");
    if (!file) return;
    bool written = fprintf(file, "%016llX %u %u\n", (unsigned long long)result->title_id,
                           (unsigned)result->type, (unsigned)result->version) > 0;
    if (fclose(file) == 0 && written && rename(temp, path) == 0) return;
    remove(temp);
}

static bool prepare_selection(const Item *base)
{
    const Item *update = base->update_index < count ? &items[base->update_index] : NULL;
    pending_count = 0;
    selection_satisfied = false;
    bool installed = item_installed(base);
    const Item **plan = realloc(pending_packages, (count + 2) * sizeof *plan);
    if (!plan) {
        snprintf(status, sizeof status, "Memória insuficiente para preparar a seleção.");
        return false;
    }
    pending_packages = plan;
    if (include_base && !installed) plan[pending_count++] = base;
    if (include_update && update && !item_installed(update)) plan[pending_count++] = update;
    if (include_dlc) {
        for (size_t i = 0; i < count; ++i) {
            const Item *dlc = &items[i];
            if (!belongs_dlc(base, dlc) || item_installed(dlc)) continue;
            bool duplicate = false;
            for (size_t j = 0; j < pending_count; ++j)
                if (plan[j]->size == dlc->size && !strcmp(plan[j]->hash, dlc->hash))
                    duplicate = true;
            if (!duplicate) plan[pending_count++] = dlc;
        }
    }
    if (!pending_count) {
        selection_satisfied = installed && include_base;
        snprintf(status, sizeof status, "Nenhum conteúdo selecionado precisa ser baixado.");
        return false;
    }
    if (!include_base && !installed) {
        snprintf(status, sizeof status, "Selecione a base ou instale-a antes dos complementos.");
        return false;
    }
    return true;
}

static bool download_selected(const Item *base)
{
    if (!prepare_selection(base)) return false;
    if (title_package(base->file) && !preflight_download(pending_packages, pending_count)) return false;
    for (size_t i = 0; i < pending_count; ++i)
        if (!download(pending_packages[i])) return false;
    return true;
}