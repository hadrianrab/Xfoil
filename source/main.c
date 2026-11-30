#include <ctype.h>
#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <switch.h>
#include "cJSON.h"
#include "md5.h"

#define DATA "sdmc:/switch/xfoil"
#define APP_VERSION "0.5.2"
#define DOWNLOADS DATA "/downloads"
#define CLEANUP_PENDING DATA "/limpar-apos-dbi.txt"
#define URL_CAP 1024
#define MAX_ITEMS 8000
#define HASH_SLOTS 16384
#define MAX_LOCAL_CATALOGS 128
#define LOCAL_INDEX_LIMIT (64 * 1024)
#define CATALOG_LIMIT (1024 * 1024)
#define FILE_LIMIT 9007199254740991LL
#define PARTIAL_TTL_SECONDS (24 * 60 * 60)
#define DOWNLOAD_BUFFER_SIZE (256 * 1024)

typedef struct {
    char title[97], game[97], requirement[97], file[97], url[URL_CAP], hash[65];
    char install_group[65], install_role[12];
    curl_off_t size;
    bool md5;
} Item;

typedef struct { char title[97], file[97]; } LocalCatalog;

typedef struct {
    FILE *file;
    curl_off_t remaining, offset, total;
    curl_off_t last_sample_bytes;
    time_t last_sample_time;
    time_t last_draw_time;
    unsigned progress_frames;
    double bytes_per_second;
    bool stopped, html;
} Transfer;

typedef struct {
    char *data;
    size_t length, capacity;
    bool overflow;
} MemoryBuffer;

static PadState pad;
static Item *items;
static size_t count;
static char sources[4][URL_CAP], status[160], filter[97];
static LocalCatalog local_catalogs[MAX_LOCAL_CATALOGS];
static size_t local_catalog_count;
static bool local_catalog_mode;
static u64 navigation_button;
static unsigned navigation_frames;
static size_t local_hash_slots[HASH_SLOTS];
static bool find_download_pair(const Item *item, const Item **base, const Item **update);
static bool extract_title_id(const Item *item, char output[17]);
static const char *inferred_role(const Item *item);

#include "hud.inc"

static bool copy_field(char *out, size_t cap, const cJSON *object,
                       const char *key, bool required)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!value && !required) {
        out[0] = 0;
        return true;
    }
    if (!cJSON_IsString(value)) return false;
    size_t length = strlen(value->valuestring);
    if (!length || length >= cap) return false;
    for (size_t i = 0; i < length; ++i)
        if ((unsigned char)value->valuestring[i] < 32 ||
            (unsigned char)value->valuestring[i] == 127) return false;
    memcpy(out, value->valuestring, length + 1);
    return true;
}

static bool https_url(const char *url)
{
    if (strncmp(url, "https://", 8) || !url[8]) return false;
    size_t host = strcspn(url + 8, "/?#");
    return host && !memchr(url + 8, '@', host) && !strpbrk(url, "\\ \r\n\t");
}

static bool safe_file(const char *name)
{
    if (!isalnum((unsigned char)name[0]) || name[strlen(name) - 1] == '.') return false;
    for (; *name; ++name)
        if (!isalnum((unsigned char)*name) && !strchr("._-", *name)) return false;
    return true;
}

static bool title_package(const char *file)
{
    const char *ext = strrchr(file, '.');
    return ext && (!strcasecmp(ext, ".nsp") || !strcasecmp(ext, ".xci"));
}

static bool mark_for_cleanup(const Item *item, const Item *paired)
{
    const Item *candidates[2] = { item, paired };
    if (!item || !title_package(item->file))
        return false;
    FILE *marker = fopen(CLEANUP_PENDING, "wb");
    if (!marker) return false;
    bool ok = true;
    for (size_t i = 0; ok && i < 2 && candidates[i]; ++i) {
        const Item *candidate = candidates[i];
        if (i && !strcmp(candidate->file, item->file)) continue;
        char path[256];
        struct stat info;
        int n = snprintf(path, sizeof path, DOWNLOADS "/%s", candidate->file);
        if (!title_package(candidate->file) || n < 0 || n >= (int)sizeof path ||
            stat(path, &info) || !S_ISREG(info.st_mode)) {
            ok = false;
            break;
        }
        ok = fprintf(marker, "%s\n%lld %lld\n", candidate->file,
                     (long long)info.st_size, (long long)info.st_mtime) > 0;
    }
    if (fclose(marker) || !ok) {
        remove(CLEANUP_PENDING);
        return false;
    }
    return true;
}

static void clear_pending_download(void)
{
    FILE *marker = fopen(CLEANUP_PENDING, "rb");
    if (!marker) return;
    char name[98], metadata[96], path[256];
    bool valid = true, removed = false, found = false;
    while (valid && fgets(name, sizeof name, marker)) {
        found = true;
        if (!strchr(name, '\n') || !fgets(metadata, sizeof metadata, marker)) {
            valid = false;
            break;
        }
        name[strcspn(name, "\r\n")] = 0;
        long long size, mtime;
        if (sscanf(metadata, "%lld %lld", &size, &mtime) != 2 || size < 1 ||
            !safe_file(name) || !title_package(name)) {
            valid = false;
            break;
        }
        int n = snprintf(path, sizeof path, DOWNLOADS "/%s", name);
        if (n < 0 || n >= (int)sizeof path) {
            valid = false;
            break;
        }
        struct stat info;
        int result = stat(path, &info);
        if (!result && S_ISREG(info.st_mode) && info.st_size == size &&
            info.st_mtime == mtime && !remove(path))
            removed = true;
        else if (!result || errno != ENOENT)
            valid = false;
    }
    fclose(marker);
    if (!valid || !found)
        snprintf(status, sizeof status, "Limpeza após DBI incompleta; confira os arquivos em downloads/.");
    else if (removed)
        snprintf(status, sizeof status, "Arquivos usados pelo DBI removidos após o retorno ao Xfoil.");
    else
        snprintf(status, sizeof status, "Os arquivos usados pelo DBI já não estavam no microSD.");
    remove(CLEANUP_PENDING);
}

static bool is_download_partial(const char *name)
{
    size_t length = strlen(name);
    if (length == 64 + 7 + 5 && !strncmp(name, "sha256-", 7) &&
        !strcmp(name + length - 5, ".part")) {
        for (size_t i = 7; i < length - 5; ++i)
            if (!isxdigit((unsigned char)name[i])) return false;
        return true;
    }
    if (length == 32 + 4 + 5 && !strncmp(name, "md5-", 4) &&
        !strcmp(name + length - 5, ".part")) {
        for (size_t i = 4; i < length - 5; ++i)
            if (!isxdigit((unsigned char)name[i])) return false;
        return true;
    }
    return false;
}

static void clear_expired_partials(void)
{
    time_t now = time(NULL);
    if (now < 1577836800) return; /* Do not expire files if the console clock is unset. */
    DIR *directory = opendir(DOWNLOADS);
    if (!directory) return;
    for (struct dirent *entry; (entry = readdir(directory));) {
        if (!is_download_partial(entry->d_name)) continue;
        char path[512];
        int n = snprintf(path, sizeof path, DOWNLOADS "/%s", entry->d_name);
        if (n < 0 || n >= (int)sizeof path) continue;
        struct stat info;
        if (stat(path, &info) == 0 && S_ISREG(info.st_mode) &&
            info.st_mtime <= now && now - info.st_mtime >= PARTIAL_TTL_SECONDS)
            remove(path);
    }
    closedir(directory);
}

static bool read_item(Item *item, const cJSON *object)
{
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(object, "size");
    const cJSON *sha256 = cJSON_GetObjectItemCaseSensitive(object, "sha256");
    const cJSON *md5 = cJSON_GetObjectItemCaseSensitive(object, "md5");
    if (!cJSON_IsNumber(size) || !(size->valuedouble >= 1 && size->valuedouble <= FILE_LIMIT))
        return false;
    item->size = (curl_off_t)size->valuedouble;
    if ((double)item->size != size->valuedouble ||
        !copy_field(item->title, sizeof item->title, object, "title", true) ||
        !copy_field(item->game, sizeof item->game, object, "game", false) ||
        !copy_field(item->requirement, sizeof item->requirement, object, "game_requirement", false) ||
        !copy_field(item->install_group, sizeof item->install_group, object, "install_group", false) ||
        !copy_field(item->install_role, sizeof item->install_role, object, "install_role", false) ||
        !copy_field(item->file, sizeof item->file, object, "file", true) ||
        !copy_field(item->url, sizeof item->url, object, "url", true) ||
        !https_url(item->url) || !safe_file(item->file) ||
        (cJSON_IsString(sha256) == cJSON_IsString(md5)))
        return false;
    if ((item->install_group[0] &&
         (strcmp(item->install_role, "base") && strcmp(item->install_role, "update"))) ||
        (!item->install_group[0] && item->install_role[0]))
        return false;
    item->md5 = cJSON_IsString(md5);
    const char *digest = item->md5 ? md5->valuestring : sha256->valuestring;
    size_t digest_length = item->md5 ? 32 : 64;
    if (strlen(digest) != digest_length) return false;
    memcpy(item->hash, digest, digest_length + 1);
    for (size_t i = 0; i < digest_length; ++i) {
        if (!isxdigit((unsigned char)item->hash[i])) return false;
        item->hash[i] = (char)tolower((unsigned char)item->hash[i]);
    }
    return true;
}

static void load_local_index(void)
{
    const char *path = DATA "/catalogo-index.json";
    FILE *file = fopen(path, "rb");
    if (!file) return;
    struct stat info;
    if (fstat(fileno(file), &info) || info.st_size <= 0 || info.st_size > LOCAL_INDEX_LIMIT) {
        fclose(file);
        snprintf(status, sizeof status, "Índice local inválido ou muito grande.");
        return;
    }
    size_t length = (size_t)info.st_size;
    char *json = malloc(length + 1);
    if (!json) {
        fclose(file);
        snprintf(status, sizeof status, "Sem memória para ler o índice local.");
        return;
    }
    bool read_ok = fread(json, 1, length, file) == length && !ferror(file);
    fclose(file);
    if (!read_ok) {
        free(json);
        snprintf(status, sizeof status, "Não foi possível ler o índice local.");
        return;
    }
    json[length] = 0;
    cJSON *root = cJSON_ParseWithLengthOpts(json, length + 1, NULL, true);
    free(json);
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "catalogs");
    const cJSON *entry;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        snprintf(status, sizeof status, "Índice local sem listas de catálogo.");
        return;
    }
    cJSON_ArrayForEach(entry, list) {
        if (local_catalog_count == MAX_LOCAL_CATALOGS) break;
        LocalCatalog *catalog = &local_catalogs[local_catalog_count];
        if (!copy_field(catalog->title, sizeof catalog->title, entry, "title", true) ||
            !copy_field(catalog->file, sizeof catalog->file, entry, "file", true) ||
            !safe_file(catalog->file) || strlen(catalog->file) < 6 ||
            strcmp(catalog->file + strlen(catalog->file) - 5, ".json"))
            continue;
        ++local_catalog_count;
    }
    cJSON_Delete(root);
    local_catalog_mode = local_catalog_count > 0;
    if (local_catalog_mode)
        snprintf(status, sizeof status, "%zu listas prontas para aparecer juntas. Pressione Y para carregar.",
                 local_catalog_count);
}

static bool append_local_page(const char *path, Item *destination, size_t *used)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    struct stat info;
    if (fstat(fileno(file), &info) || info.st_size <= 0 || info.st_size > CATALOG_LIMIT) {
        fclose(file);
        return false;
    }
    size_t length = (size_t)info.st_size;
    char *json = malloc(length + 1);
    if (!json) {
        fclose(file);
        return false;
    }
    bool read_ok = fread(json, 1, length, file) == length && !ferror(file);
    fclose(file);
    json[length] = 0;
    cJSON *root = read_ok ? cJSON_ParseWithLengthOpts(json, length + 1, NULL, true) : NULL;
    free(json);
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "files");
    bool valid = cJSON_IsArray(list);
    const cJSON *entry;
    if (valid) {
        cJSON_ArrayForEach(entry, list) {
            if (*used >= MAX_ITEMS) break;
            Item item;
            if (!read_item(&item, entry)) continue;
            uint64_t fingerprint = UINT64_C(1469598103934665603);
            fingerprint ^= item.md5 ? 1U : 0U;
            fingerprint *= UINT64_C(1099511628211);
            for (const unsigned char *p = (const unsigned char *)item.hash; *p; ++p) {
                fingerprint ^= *p;
                fingerprint *= UINT64_C(1099511628211);
            }
            fingerprint ^= (uint64_t)item.size;
            fingerprint *= UINT64_C(1099511628211);
            size_t slot = (size_t)fingerprint & (HASH_SLOTS - 1);
            while (local_hash_slots[slot]) {
                const Item *previous = &destination[local_hash_slots[slot] - 1];
                if (previous->md5 == item.md5 && previous->size == item.size &&
                    !strcmp(previous->hash, item.hash))
                    break;
                slot = (slot + 1) & (HASH_SLOTS - 1);
            }
            if (local_hash_slots[slot]) continue;
            destination[*used] = item;
            local_hash_slots[slot] = *used + 1;
            ++*used;
        }
    }
    cJSON_Delete(root);
    return valid;
}

static bool looks_like_html(const char *data, size_t length)
{
    size_t i = 0;
    while (i < length && (data[i] == ' ' || data[i] == '\r' || data[i] == '\n' || data[i] == '\t')) ++i;
    static const char *const markers[] = {"<!doctype html", "<html", "<head"};
    for (size_t m = 0; m < sizeof markers / sizeof markers[0]; ++m) {
        size_t n = strlen(markers[m]);
        size_t compared = length - i < n ? length - i : n;
        size_t j = 0;
        while (j < compared && tolower((unsigned char)data[i + j]) == markers[m][j]) ++j;
        if (j == compared && compared > 0) return true;
    }
    return false;
}

static size_t write_data(char *data, size_t size, size_t count_bytes, void *opaque)
{
    Transfer *transfer = opaque;
    if (transfer->total && size && count_bytes <= SIZE_MAX / size &&
        looks_like_html(data, size * count_bytes)) {
        transfer->html = true;
        return 0;
    }
    if (!size || count_bytes > (uint64_t)transfer->remaining / size) return 0;
    size_t written = fwrite(data, 1, size * count_bytes, transfer->file);
    transfer->remaining -= written;
    return written;
}

static size_t memory_data(char *data, size_t size, size_t count_bytes, void *opaque)
{
    MemoryBuffer *buffer = opaque;
    if (!size || count_bytes > SIZE_MAX / size) return 0;
    size_t length = size * count_bytes;
    if (length > 64 * 1024 - buffer->length) {
        buffer->overflow = true;
        return 0;
    }
    size_t needed = buffer->length + length + 1;
    if (needed > buffer->capacity) {
        size_t capacity = buffer->capacity ? buffer->capacity : 4096;
        while (capacity < needed) capacity *= 2;
        char *replacement = realloc(buffer->data, capacity);
        if (!replacement) return 0;
        buffer->data = replacement;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
    buffer->data[buffer->length] = 0;
    return length;
}

static bool html_attribute(const char *tag, const char *end, const char *name,
                           char *out, size_t capacity)
{
    const char *p = tag;
    size_t wanted = strlen(name);
    while (p < end && *p != '<') ++p;
    if (p < end) ++p;
    while (p < end && (isalnum((unsigned char)*p) || *p == '-' || *p == '_')) ++p;
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == '/' || *p == '>')) ++p;
        if (p == end) break;
        const char *key = p;
        while (p < end && (isalnum((unsigned char)*p) || *p == '-' || *p == '_')) ++p;
        if (p == key) { ++p; continue; }
        size_t key_length = (size_t)(p - key);
        while (p < end && isspace((unsigned char)*p)) ++p;
        const char *value = p;
        size_t value_length = 0;
        if (p < end && *p == '=') {
            ++p;
            while (p < end && isspace((unsigned char)*p)) ++p;
            if (p == end) break;
            char quote = (*p == '"' || *p == '\'') ? *p++ : 0;
            value = p;
            while (p < end && (quote ? *p != quote : !isspace((unsigned char)*p) && *p != '>')) ++p;
            value_length = (size_t)(p - value);
            if (quote && p < end) ++p;
        }
        if (key_length == wanted && !strncasecmp(key, name, wanted)) {
            if (!value_length || value_length >= capacity) return false;
            memcpy(out, value, value_length);
            out[value_length] = 0;
            return true;
        }
    }
    return false;
}

static char *find_case_insensitive(char *text, const char *needle)
{
    size_t length = strlen(needle);
    if (!length) return text;
    for (; *text; ++text)
        if (!strncasecmp(text, needle, length)) return text;
    return NULL;
}

static void decode_html_entities(char *value)
{
    const struct { const char *entity, *replacement; } entities[] = {
        {"&amp;", "&"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&lt;", "<"}, {"&gt;", ">"}
    };
    for (size_t i = 0; i < sizeof entities / sizeof entities[0]; ++i) {
        char *at;
        while ((at = strstr(value, entities[i].entity))) {
            size_t from = strlen(entities[i].entity), to = strlen(entities[i].replacement);
            memmove(at + to, at + from, strlen(at + from) + 1);
            memcpy(at, entities[i].replacement, to);
        }
    }
}

static bool google_https_url(const char *url)
{
    if (strncmp(url, "https://", 8)) return false;
    const char *host = url + 8;
    size_t length = strcspn(host, "/?#:");
    if (!length || memchr(host, '@', length)) return false;
    return (length >= 11 && !strncasecmp(host + length - 11, ".google.com", 11)) ||
           (length == 10 && !strncasecmp(host, "google.com", 10));
}

static bool google_confirmation_url(const char *url, char output[URL_CAP])
{
    if (R_FAILED(socketInitializeDefault())) return false;
    CURL *curl = curl_easy_init();
    MemoryBuffer page = {0};
    bool ok = false;
    if (!curl) { socketExit(); return false; }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, DATA "/cacert.pem");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 35L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 Xfoil/" APP_VERSION);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, memory_data);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &page);
    CURLcode result = curl_easy_perform(curl);
    char *effective = NULL;
    curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
    if (result == CURLE_OK && !page.overflow && page.data && effective && google_https_url(effective)) {
        char *form = page.data;
        while ((form = find_case_insensitive(form, "<form"))) {
            char *tag_end = strchr(form, '>');
            if (!tag_end) break;
            char action[URL_CAP], method[16];
            bool has_action = html_attribute(form, tag_end + 1, "action", action, sizeof action);
            bool has_method = html_attribute(form, tag_end + 1, "method", method, sizeof method);
            if (has_action) decode_html_entities(action);
            if (has_method) decode_html_entities(method);
            char *form_end = find_case_insensitive(tag_end + 1, "</form>");
            if (!form_end) form_end = page.data + page.length;
            if (has_action && google_https_url(action) &&
                (!has_method || !strcasecmp(method, "get"))) {
                size_t used = (size_t)snprintf(output, URL_CAP, "%s", action);
                bool has_query = strchr(output, '?') != NULL;
                char *input = tag_end + 1;
                while (input < form_end) {
                    input = find_case_insensitive(input, "<input");
                    if (!input || input >= form_end) break;
                    char *input_end = strchr(input, '>');
                    if (!input_end || input_end > form_end) break;
                    char type[16], key[128], value[512];
                    bool hidden = html_attribute(input, input_end + 1, "type", type, sizeof type) &&
                                  !strcasecmp(type, "hidden");
                    bool have_key = html_attribute(input, input_end + 1, "name", key, sizeof key);
                    bool have_value = html_attribute(input, input_end + 1, "value", value, sizeof value);
                    input = input_end + 1;
                    if (!hidden || !have_key || !have_value || !key[0]) continue;
                    decode_html_entities(key);
                    decode_html_entities(value);
                    char *escaped_key = curl_easy_escape(curl, key, 0);
                    char *escaped_value = curl_easy_escape(curl, value, 0);
                    if (!escaped_key || !escaped_value) {
                        if (escaped_key) curl_free(escaped_key);
                        if (escaped_value) curl_free(escaped_value);
                        used = URL_CAP;
                        break;
                    }
                    int written = snprintf(output + used, URL_CAP - used, "%c%s=%s",
                                          has_query ? '&' : '?', escaped_key, escaped_value);
                    curl_free(escaped_key);
                    curl_free(escaped_value);
                    if (written < 0 || (size_t)written >= URL_CAP - used) {
                        used = URL_CAP;
                        break;
                    }
                    used += (size_t)written;
                    has_query = true;
                }
                if (used < URL_CAP && used > strlen(action) && google_https_url(output)) ok = true;
                break;
            }
            form = form_end;
        }
    }
    free(page.data);
    curl_easy_cleanup(curl);
    socketExit();
    return ok;
}

static int progress(void *opaque, curl_off_t total, curl_off_t now,
                    curl_off_t upload_total, curl_off_t upload_now)
{
    (void)total;
    (void)upload_total;
    (void)upload_now;
    Transfer *transfer = opaque;
    padUpdate(&pad);
    if (!appletMainLoop() || (padGetButtonsDown(&pad) & HidNpadButton_B)) {
        transfer->stopped = true;
        return 1;
    }
    if (transfer->total) {
        time_t current_time = time(NULL);
        curl_off_t downloaded = transfer->offset + now;
        if (!transfer->last_sample_time) {
            transfer->last_sample_time = current_time;
            transfer->last_sample_bytes = downloaded;
        } else if (current_time > transfer->last_sample_time) {
            time_t seconds = current_time - transfer->last_sample_time;
            transfer->bytes_per_second = (double)(downloaded - transfer->last_sample_bytes) /
                                         (double)seconds;
            transfer->last_sample_time = current_time;
            transfer->last_sample_bytes = downloaded;
        }
        int percent = (int)((transfer->offset + now) * 100 / transfer->total);
        bool refresh = current_time > transfer->last_draw_time;
        if (!current_time && ++transfer->progress_frames >= 8) {
            refresh = true;
            transfer->progress_frames = 0;
        }
        if (refresh && percent <= 100) {
            char downloaded_text[32], total_text[32], remaining_text[32], rate_text[32];
            char eta[32], details[256];
            human_size(downloaded_text, sizeof downloaded_text, (double)downloaded, false);
            human_size(total_text, sizeof total_text, (double)transfer->total, false);
            curl_off_t remaining = transfer->total > downloaded ? transfer->total - downloaded : 0;
            human_size(remaining_text, sizeof remaining_text, (double)remaining, false);
            if (transfer->bytes_per_second > 0.0) {
                human_size(rate_text, sizeof rate_text, transfer->bytes_per_second, true);
                uint64_t seconds = (uint64_t)((double)remaining / transfer->bytes_per_second);
                if (seconds >= 3600)
                    snprintf(eta, sizeof eta, "%lluh %02llum", (unsigned long long)(seconds / 3600),
                             (unsigned long long)((seconds % 3600) / 60));
                else
                    snprintf(eta, sizeof eta, "%llum %02llus", (unsigned long long)(seconds / 60),
                             (unsigned long long)(seconds % 60));
            } else {
                snprintf(rate_text, sizeof rate_text, "calculando");
                snprintf(eta, sizeof eta, "calculando");
            }
            snprintf(details, sizeof details,
                     "Baixado %s / %s | falta %s\nTaxa %s | tempo restante %s",
                     downloaded_text, total_text, remaining_text, rate_text, eta);
            draw_task("Baixando arquivo", details, percent);
            transfer->last_draw_time = current_time;
        }
    }
    return 0;
}

static CURLcode transfer_file(const char *url, Transfer *transfer)
{
    if (R_FAILED(socketInitializeDefault())) return CURLE_COULDNT_CONNECT;
    CURL *curl = curl_easy_init();
    CURLcode result = CURLE_FAILED_INIT;
    if (curl) {
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(curl, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
        curl_easy_setopt(curl, CURLOPT_CAINFO, DATA "/cacert.pem");
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 25L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, transfer->total ? 1800L : 35L);
        curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, (long)DOWNLOAD_BUFFER_SIZE);
        curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, transfer->offset);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_data);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, transfer);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "Xfoil/" APP_VERSION);
        result = curl_easy_perform(curl);
        curl_easy_cleanup(curl);
    }
    socketExit();
    return result;
}

static void load_catalog(const char *source)
{
    bool local = local_catalog_mode;
    if (local) {
        Item *replacement = calloc(MAX_ITEMS, sizeof *replacement);
        size_t valid_count = 0, failed_pages = 0;
        memset(local_hash_slots, 0, sizeof local_hash_slots);
        if (!replacement) {
            snprintf(status, sizeof status, "Sem memória para juntar o catálogo.");
            return;
        }
        for (size_t i = 0; i < local_catalog_count; ++i) {
            char page[160];
            int length = snprintf(page, sizeof page, DATA "/%s", local_catalogs[i].file);
            if (length < 0 || (size_t)length >= sizeof page ||
                !append_local_page(page, replacement, &valid_count))
                ++failed_pages;
        }
        if (!valid_count) {
            free(replacement);
            snprintf(status, sizeof status, "Nenhuma lista local pôde ser carregada.");
            return;
        }
        free(items);
        items = replacement;
        count = valid_count;
        snprintf(status, sizeof status, failed_pages ?
                 "Catálogo parcial: %zu jogos; %zu lista(s) falharam." :
                 "Catálogo único: %zu jogos de %zu listas.",
                 valid_count, failed_pages ? failed_pages : local_catalog_count);
        return;
    }
    const char *path = DATA "/catalog.tmp";
    FILE *file = fopen(path, "w+b");
    if (!file) {
        snprintf(status, sizeof status, "Nao foi possivel abrir o arquivo temporario.");
        return;
    }
    CURLcode result = CURLE_OK;
    size_t length = 0;
    Transfer transfer = {.file = file, .remaining = CATALOG_LIMIT};
    result = transfer_file(source, &transfer);
    length = CATALOG_LIMIT - transfer.remaining;
    char *json = result == CURLE_OK ? malloc(length + 1) : NULL;
    Item *replacement = NULL;
    size_t valid_count = 0;
    bool valid_catalog = false;
    if (json && !fseek(file, 0, SEEK_SET) && fread(json, 1, length, file) == length) {
        json[length] = 0;
        cJSON *root = cJSON_ParseWithLengthOpts(json, length + 1, NULL, true);
        const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "files");
        const cJSON *entry;
        if (cJSON_IsArray(list)) {
            size_t capacity = (size_t)cJSON_GetArraySize(list);
            if (capacity > MAX_ITEMS) capacity = MAX_ITEMS;
            if (capacity) replacement = malloc(capacity * sizeof *replacement);
            valid_catalog = !capacity || replacement;
            if (replacement) {
                cJSON_ArrayForEach(entry, list) {
                    if (valid_count == capacity) break;
                    if (read_item(&replacement[valid_count], entry)) ++valid_count;
                }
                valid_catalog = valid_count > 0;
            }
        }
        cJSON_Delete(root);
    }
    free(json);
    fclose(file);
    if (!local) remove(path);
    if (valid_catalog) {
        free(items);
        items = replacement;
        count = valid_count;
        snprintf(status, sizeof status, "%zu arquivos com checksum válido.", count);
    } else if (result != CURLE_OK) {
        snprintf(status, sizeof status, "Catalogo: %s.", curl_easy_strerror(result));
    } else {
        free(replacement);
        snprintf(status, sizeof status, "Catalogo invalido ou memoria insuficiente.");
    }
}

static bool verify_file(const char *path, const Item *item)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    Sha256Context context;
    unsigned char digest[32], buffer[8192];
    char hex[65];
    Md5Context md5_context;
    if (item->md5) md5_init(&md5_context);
    else sha256ContextCreate(&context);
    curl_off_t total = 0;
    size_t bytes;
    while ((bytes = fread(buffer, 1, sizeof buffer, file)) != 0) {
        if (item->md5) md5_update(&md5_context, buffer, bytes);
        else sha256ContextUpdate(&context, buffer, bytes);
        total += bytes;
    }
    bool valid = !ferror(file) && total == item->size;
    fclose(file);
    if (item->md5) {
        unsigned char md5_digest[16];
        md5_final(&md5_context, md5_digest);
        for (size_t i = 0; i < sizeof md5_digest; ++i)
            snprintf(hex + i * 2, 3, "%02x", md5_digest[i]);
        hex[32] = 0;
    } else {
        sha256ContextGetHash(&context, digest);
        for (size_t i = 0; i < sizeof digest; ++i)
            snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    return valid && !strcmp(hex, item->hash);
}

static bool download(const Item *item)
{
    char final[256], partial[256];
    snprintf(final, sizeof final, DOWNLOADS "/%s", item->file);
    snprintf(partial, sizeof partial, DOWNLOADS "/%s-%s.part",
             item->md5 ? "md5" : "sha256", item->hash);
    struct stat info;
    if (!stat(final, &info)) {
        draw_task("Verificando arquivo", item->file, -1);
        bool valid = verify_file(final, item);
        snprintf(status, sizeof status, "%s", valid ?
                 "O arquivo ja foi baixado e conferido." : "Ja existe outro arquivo com este nome.");
        return valid;
    }
    curl_off_t offset = stat(partial, &info) == 0 ? info.st_size : 0;
    if (offset > item->size) {
        if (remove(partial)) {
            snprintf(status, sizeof status, "Nao foi possivel limpar o parcial invalido.");
            return false;
        }
        offset = 0;
    }
    if (offset < item->size) {
        FILE *file = fopen(partial, offset ? "ab" : "wb");
        if (!file) {
            snprintf(status, sizeof status, "Nao foi possivel gravar no microSD.");
            return false;
        }
        setvbuf(file, NULL, _IOFBF, DOWNLOAD_BUFFER_SIZE);
        Transfer transfer = {.file = file, .remaining = item->size - offset,
                             .offset = offset, .total = item->size,
                             .last_sample_bytes = offset};
        CURLcode result = transfer_file(item->url, &transfer);
        if (fclose(file) && result == CURLE_OK) result = CURLE_WRITE_ERROR;
        if (transfer.html) {
            char confirmed[URL_CAP];
            if (!google_confirmation_url(item->url, confirmed)) {
                snprintf(status, sizeof status,
                         "Google Drive não aceitou o link. Compartilhe como 'qualquer pessoa com o link'; não precisa de senha no Xfoil.");
                return false;
            }
            file = fopen(partial, offset ? "ab" : "wb");
            if (!file) {
                snprintf(status, sizeof status, "Nao foi possivel continuar a gravacao no microSD.");
                return false;
            }
            setvbuf(file, NULL, _IOFBF, DOWNLOAD_BUFFER_SIZE);
            transfer = (Transfer){.file = file, .remaining = item->size - offset,
                                  .offset = offset, .total = item->size,
                                  .last_sample_bytes = offset};
            result = transfer_file(confirmed, &transfer);
            if (fclose(file) && result == CURLE_OK) result = CURLE_WRITE_ERROR;
        }
        if (result != CURLE_OK || transfer.remaining) {
            if (result == CURLE_RANGE_ERROR) {
                remove(partial);
                snprintf(status, sizeof status, "Servidor sem retomada. Pressione A para reiniciar.");
            } else {
                snprintf(status, sizeof status, "Download incompleto: %s. Pressione A para retomar.",
                         transfer.stopped ? "cancelado" :
                         result == CURLE_OK ? "tamanho curto" : curl_easy_strerror(result));
            }
            return false;
        }
    }
    draw_task("Conferindo checksum", item->file, -1);
    if (!verify_file(partial, item)) {
        remove(partial);
        snprintf(status, sizeof status, "Checksum ou tamanho divergente. Arquivo descartado.");
    } else if (rename(partial, final)) {
        snprintf(status, sizeof status, "Arquivo conferido. Falha ao renomear o parcial.");
    } else {
        snprintf(status, sizeof status, "Arquivo baixado e verificado em downloads/.");
        return true;
    }
    return false;
}

static bool contains_text_ci(const char *text, const char *needle)
{
    size_t length = strlen(needle);
    for (; *text; ++text) {
        size_t i = 0;
        while (i < length && text[i] &&
               tolower((unsigned char)text[i]) == tolower((unsigned char)needle[i])) ++i;
        if (i == length) return true;
    }
    return false;
}

static bool find_title_id_in(const char *text, char output[17])
{
    for (size_t i = 0; text[i]; ++i) {
        if (i && isxdigit((unsigned char)text[i - 1])) continue;
        size_t j = 0;
        while (j < 16 && isxdigit((unsigned char)text[i + j])) ++j;
        if (j == 16 && !isxdigit((unsigned char)text[i + j])) {
            for (j = 0; j < 16; ++j) output[j] = (char)toupper((unsigned char)text[i + j]);
            output[16] = 0;
            return true;
        }
    }
    return false;
}

static bool extract_title_id(const Item *item, char output[17])
{
    return find_title_id_in(item->title, output) || find_title_id_in(item->game, output) ||
           find_title_id_in(item->file, output);
}

static const char *inferred_role(const Item *item)
{
    if (contains_text_ci(item->title, "update") || contains_text_ci(item->file, "update"))
        return "update";
    if (contains_text_ci(item->title, "base") || contains_text_ci(item->file, "base") ||
        contains_text_ci(item->title, "v0") || contains_text_ci(item->file, "v0"))
        return "base";
    return NULL;
}

static bool find_download_pair(const Item *item, const Item **base, const Item **update)
{
    *base = NULL;
    *update = NULL;
    if (!item) return false;
    char title_id[17] = {0};
    bool explicit_group = item->install_group[0] && item->install_role[0];
    if (!explicit_group && !extract_title_id(item, title_id)) return false;
    for (size_t i = 0; i < count; ++i) {
        const Item *candidate = &items[i];
        if (explicit_group) {
            if (strcmp(candidate->install_group, item->install_group)) continue;
        } else {
            if (candidate->install_group[0]) continue;
            char candidate_id[17] = {0};
            if (!extract_title_id(candidate, candidate_id) || strcmp(candidate_id, title_id)) continue;
        }
        const char *role = candidate->install_role[0] ? candidate->install_role : inferred_role(candidate);
        if (!role) continue;
        if (!strcmp(role, "base")) {
            if (*base) return false;
            *base = candidate;
        } else if (!strcmp(role, "update")) {
            if (*update) return false;
            *update = candidate;
        }
    }
    return *base && *update && *base != *update &&
           title_package((*base)->file) && title_package((*update)->file);
}

static bool download_selected(const Item *item)
{
    const Item *base, *update;
    if (!find_download_pair(item, &base, &update))
        return download(item);
    draw_task("Download em sequência", "Base v0 primeiro; depois, o update.", -1);
    if (!download(base)) return false;
    snprintf(status, sizeof status, "Base v0 conferida; iniciando o update.");
    return download(update);
}

static bool open_dbi(const Item *item)
{
    char path[256];
    snprintf(path, sizeof path, DOWNLOADS "/%s", item->file);
    FILE *file = fopen(path, "rb");
    char magic[4];
    bool xci = !strcasecmp(strrchr(item->file, '.'), ".xci");
    bool valid = file && (!xci || !fseek(file, 0x100, SEEK_SET)) &&
                 fread(magic, 1, sizeof magic, file) == sizeof magic &&
                 !memcmp(magic, xci ? "HEAD" : "PFS0", sizeof magic);
    if (file) fclose(file);
    if (!valid) {
        snprintf(status, sizeof status, "O arquivo baixado nao tem o formato NSP ou XCI esperado.");
        return false;
    }
    if (!envHasNextLoad()) {
        snprintf(status, sizeof status, "Abra o DBI pelo Homebrew Menu. Arquivo em switch/xfoil/downloads.");
        return false;
    }
    static const char *const locations[] = {
        "sdmc:/switch/DBI/DBI.nro", "sdmc:/switch/dbi.nro"
    };
    for (size_t i = 0; i < sizeof locations / sizeof *locations; ++i) {
        file = fopen(locations[i], "rb");
        if (!file) continue;
        valid = !fseek(file, 0x10, SEEK_SET) &&
                fread(magic, 1, sizeof magic, file) == sizeof magic &&
                !memcmp(magic, "NRO0", sizeof magic);
        fclose(file);
        if (valid) {
            const Item *base, *update;
            bool paired = find_download_pair(item, &base, &update);
            const Item *other = paired ? (item == base ? update : base) : NULL;
            bool cleanup_scheduled = mark_for_cleanup(item, other);
            if (R_SUCCEEDED(envSetNextLoad(locations[i], locations[i]))) {
                if (!cleanup_scheduled)
                    snprintf(status, sizeof status, "DBI aberto; limpeza automática não pôde ser agendada.");
                return true;
            }
            if (cleanup_scheduled) remove(CLEANUP_PENDING);
        }
    }
    snprintf(status, sizeof status, "DBI indisponivel. Arquivo salvo em switch/xfoil/downloads.");
    return false;
}

static bool keyboard(char *text, size_t size, const char *prompt)
{
    SwkbdConfig keyboard_config;
    if (R_FAILED(swkbdCreate(&keyboard_config, 0))) return false;
    swkbdConfigMakePresetDefault(&keyboard_config);
    swkbdConfigSetGuideText(&keyboard_config, prompt);
    swkbdConfigSetStringLenMax(&keyboard_config, (u32)(size - 1));
    swkbdConfigSetInitialText(&keyboard_config, text);
    Result result = swkbdShow(&keyboard_config, text, size);
    swkbdClose(&keyboard_config);
    return R_SUCCEEDED(result);
}

static bool contains(const char *text, const char *query)
{
    if (!*query) return true;
    for (; *text; ++text) {
        size_t i = 0;
        while (query[i] && text[i] &&
               tolower((unsigned char)query[i]) == tolower((unsigned char)text[i])) ++i;
        if (!query[i]) return true;
    }
    return false;
}

static u64 repeated_vertical(u64 pressed, u64 held)
{
    const u64 directions = HidNpadButton_AnyDown | HidNpadButton_AnyUp;
    u64 direction = pressed & directions;
    if (direction) {
        navigation_button = (direction & HidNpadButton_AnyDown) ?
                            HidNpadButton_AnyDown : HidNpadButton_AnyUp;
        navigation_frames = 0;
        return navigation_button;
    }
    direction = held & directions;
    direction = (direction & HidNpadButton_AnyDown) ? HidNpadButton_AnyDown :
                (direction & HidNpadButton_AnyUp) ? HidNpadButton_AnyUp : 0;
    if (!direction || direction != navigation_button) {
        navigation_button = direction;
        navigation_frames = 0;
        return 0;
    }
    if (++navigation_frames >= 16 && (navigation_frames - 16) % 5 == 0)
        return direction;
    return 0;
}

int main(void)
{
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    Result screen = framebufferCreate(&display, nwindowGetDefault(), UI_WIDTH, UI_HEIGHT,
                                      PIXEL_FORMAT_RGBA_8888, 2);
    if (R_SUCCEEDED(screen)) {
        screen = framebufferMakeLinear(&display);
        if (R_FAILED(screen)) framebufferClose(&display);
    }
    if (R_FAILED(screen)) return 1;
    mkdir(DATA, 0777);
    mkdir(DOWNLOADS, 0777);
    clear_pending_download();
    clear_expired_partials();
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        draw_task("Falha ao inicializar HTTPS", "+  Sair", -1);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            svcSleepThread(16000000);
        }
        framebufferClose(&display);
        return 1;
    }
    for (size_t i = 0; i < 4; ++i) {
        char path[80];
        snprintf(path, sizeof path, DATA "/servidor-%zu.txt", i + 1);
        FILE *config = fopen(path, "r");
        if (!config && errno == ENOENT) {
            snprintf(path, sizeof path, "sdmc:/switch/indicax-servers/servidor-%zu.txt", i + 1);
            config = fopen(path, "r");
        }
        if (config) {
            if (fgets(sources[i], URL_CAP, config)) sources[i][strcspn(sources[i], "\r\n")] = 0;
            fclose(config);
        }
    }
    load_local_index();
    size_t selected = 0, server = 0, matches = 0, visible[MAX_ITEMS];
    bool confirm = false, ready = false, redraw = true, refresh_matches = true;
    while (appletMainLoop()) {
        if (refresh_matches) {
            matches = 0;
            for (size_t i = 0; i < count; ++i)
                if (contains(items[i].title, filter) || contains(items[i].game, filter))
                    visible[matches++] = i;
            if (selected >= matches) selected = 0;
            refresh_matches = false;
        }
        if (redraw) {
            draw_hud(server, selected, visible, matches, confirm, ready);
            redraw = false;
        }
        padUpdate(&pad);
        u64 buttons = padGetButtonsDown(&pad);
        if (!confirm)
            buttons |= repeated_vertical(buttons, padGetButtons(&pad));
        else {
            navigation_button = 0;
            navigation_frames = 0;
        }
        if (buttons & HidNpadButton_Plus) break;
        if ((buttons & HidNpadButton_B) && confirm) {
            confirm = false;
            ready = false;
            redraw = true;
            continue;
        }
        if (confirm && matches && (buttons & HidNpadButton_A)) {
            const Item *item = &items[visible[selected]];
            if (ready) {
                if (open_dbi(item)) break;
            } else {
                ready = download_selected(item) && title_package(item->file);
            }
        } else if (!confirm) {
            if (buttons & HidNpadButton_R) {
                if (local_catalog_mode) {
                    local_catalog_mode = false;
                    server = 0;
                } else if (server < 3) {
                    ++server;
                } else if (local_catalog_count) {
                    local_catalog_mode = true;
                } else {
                    server = 0;
                }
                free(items);
                items = NULL;
                count = 0;
                refresh_matches = true;
                filter[0] = 0;
                snprintf(status, sizeof status, "%s", local_catalog_mode ?
                         "Pressione Y para carregar todas as listas juntas." :
                         "Pressione Y para carregar este catálogo.");
            }
            if ((buttons & HidNpadButton_AnyDown) && selected + 1 < matches) ++selected;
            if ((buttons & HidNpadButton_AnyUp) && selected) --selected;
            if ((buttons & HidNpadButton_A) && matches && count) {
                confirm = true;
                status[0] = 0;
            }
            if ((buttons & HidNpadButton_L) && keyboard(filter, sizeof filter, "Buscar jogo ou arquivo"))
                refresh_matches = true;
            if (buttons & HidNpadButton_X) {
                bool was_local = local_catalog_mode;
                local_catalog_mode = false;
                char address[URL_CAP];
                memcpy(address, sources[server], sizeof address);
                if (keyboard(address, sizeof address, "URL HTTPS do catalogo JSON")) {
                    if (!https_url(address)) {
                        snprintf(status, sizeof status, "URL HTTPS invalida.");
                        local_catalog_mode = was_local;
                    } else {
                        memcpy(sources[server], address, sizeof address);
                        free(items);
                        items = NULL;
                        count = 0;
                        refresh_matches = true;
                        char path[80];
                        snprintf(path, sizeof path, DATA "/servidor-%zu.txt", server + 1);
                        FILE *config = fopen(path, "w");
                        bool saved = false;
                        if (config) {
                            saved = fprintf(config, "%s\n", address) > 0;
                            if (fclose(config)) saved = false;
                        }
                        snprintf(status, sizeof status, "%s", saved ?
                                 "Pressione Y para carregar o catalogo." :
                                 "Servidor ajustado nesta sessao. O microSD nao salvou a URL.");
                    }
                } else local_catalog_mode = was_local;
            }
            if (buttons & HidNpadButton_Y) {
                if (local_catalog_mode) {
                    draw_task("Carregando lista local", "B  Cancelar", -1);
                    load_catalog(NULL);
                    refresh_matches = true;
                } else if (https_url(sources[server])) {
                    draw_task("Carregando catálogo", "B  Cancelar", -1);
                    load_catalog(sources[server]);
                    refresh_matches = true;
                } else snprintf(status, sizeof status, "Informe primeiro um servidor HTTPS com X.");
            }
        }
        redraw |= buttons != 0;
        svcSleepThread(16000000);
    }
    free(items);
    curl_global_cleanup();
    framebufferClose(&display);
    return 0;
}
