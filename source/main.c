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
#include "installer.h"

#define DATA "sdmc:/switch/xfoil"
#define APP_VERSION "0.7.5"
#define DOWNLOADS DATA "/downloads"
#define URL_CAP 1024
#define MAX_REMOTE_ITEMS 8000
#define MAX_LOCAL_CATALOGS 128
#define LOCAL_INDEX_LIMIT (64 * 1024)
#define CATALOG_LIMIT (1024 * 1024)
#define STORE_CATALOG_LIMIT (6 * 1024 * 1024)
#define FILE_LIMIT 9007199254740991LL
#define PARTIAL_TTL_SECONDS (24 * 60 * 60)
#define DOWNLOAD_BUFFER_SIZE (256 * 1024)

typedef struct {
    char title[97], game[97], requirement[97], file[97], url[URL_CAP], hash[65];
    char install_group[65], install_role[12];
    curl_off_t size;
    bool md5, update, addon, version_known, duplicate;
    uint64_t title_id;
    uint32_t version;
    size_t update_index, queue_order;
    char match_name[97];
} Item;

typedef struct { char title[97], file[97]; } LocalCatalog;

typedef struct {
    FILE *file;
    const Item *item;
    curl_off_t remaining, offset, total;
    curl_off_t last_sample_bytes;
    time_t last_sample_time;
    time_t last_draw_time;
    unsigned progress_frames;
    double bytes_per_second;
    bool stopped, html;
    long http_status;
    CURL *private_request;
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
static const char *local_catalog_dir;
static InstStorage install_storage = INST_STORAGE_SD;
static int64_t install_free_bytes[2] = { -1, -1 };
static bool installer_ready;
static bool find_download_pair(const Item *item, const Item **base, const Item **update);
static void link_catalog_updates(void);
static bool include_base, include_update, include_dlc;
static unsigned content_focus;
static const Item **pending_packages;
static size_t pending_count;
static size_t queue_count, queue_next;
static bool user_cancelled, selection_satisfied, queue_running;
typedef enum { QUEUE_WAITING, QUEUE_DOWNLOAD, QUEUE_INSTALL, QUEUE_DONE, QUEUE_ERROR, QUEUE_PAUSED } QueueState;
typedef struct { Item *item; QueueState state; char error[160]; } QueueRow;
static QueueRow *queue_rows;
static size_t queue_length, queue_current, queue_done, queue_errors;
static bool belongs_dlc(const Item *base, const Item *addon);

static const char *game_name(const Item *item);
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

static char store_origin[URL_CAP], store_token[65];

static bool store_catalog_origin(const char *url, char origin[URL_CAP])
{
    if (!https_url(url)) return false;
    const char *path = strchr(url + 8, '/');
    if (!path || strcmp(path, "/api/catalog") || strpbrk(url, "?#%")) return false;
    size_t length = (size_t)(path - url);
    if (length >= URL_CAP - sizeof("/api/login")) return false;
    memcpy(origin, url, length);
    origin[length] = 0;
    return true;
}

static bool store_file_url(const char *url, const char *origin)
{
    size_t length = strlen(origin);
    if (!length || strncmp(url, origin, length) || strncmp(url + length, "/api/files/", 11))
        return false;
    const char *id = url + length + 11;
    return strlen(id) == 48 && strspn(id, "0123456789abcdef") == 48;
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
    return ext && (!strcasecmp(ext, ".nsp") || !strcasecmp(ext, ".xci") || !strcasecmp(ext, ".nsz"));
}

static bool is_download_partial(const char *name)
{
    size_t prefix = !strncmp(name, "sha256-", 7) ? 7 : !strncmp(name, "md5-", 4) ? 4 : 0;
    if (!prefix) return false;
    size_t end = prefix + (prefix == 7 ? 64 : 32);
    if (strlen(name) < end || (strcmp(name + end, ".part") && strcmp(name + end, ".big.part")))
        return false;
    for (size_t i = prefix; i < end; ++i)
        if (!isxdigit((unsigned char)name[i])) return false;
    return true;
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
    *item = (Item){0};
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
    local_catalog_dir = DATA "/catalogos";
    FILE *file = fopen(DATA "/catalogos/catalogo-index.json", "rb");
    if (!file && errno == ENOENT) {
        local_catalog_dir = DATA;
        file = fopen(DATA "/catalogo-index.json", "rb");
    }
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

static bool append_local_page(const char *path, Item **destination, size_t *used, size_t *capacity)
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
    size_t start = *used;
    if (valid) {
        cJSON_ArrayForEach(entry, list) {
            Item item;
            if (!read_item(&item, entry)) continue;
            if (*used == *capacity) {
                size_t next = *capacity ? *capacity + *capacity / 2 : 512;
                if (next <= *capacity || next > SIZE_MAX / sizeof item) {
                    valid = false;
                    break;
                }
                Item *resized = realloc(*destination, next * sizeof item);
                if (!resized) {
                    valid = false;
                    break;
                }
                *destination = resized;
                *capacity = next;
            }
            (*destination)[(*used)++] = item;
        }
    }
    if (!valid) *used = start;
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
    if (transfer->private_request) {
        long response = 0;
        curl_easy_getinfo(transfer->private_request, CURLINFO_RESPONSE_CODE, &response);
        if (response != (transfer->offset ? 206 : 200)) return 0;
    }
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

static const char *game_name(const Item *item)
{
    if (item->game[0]) return item->game;
    const char *prefix = strstr(item->title, " · ");
    return prefix ? prefix + strlen(" · ") : item->title;
}

static void transfer_context(const Item *item, char context[64])
{
    const char *format = strrchr(item->file, '.');
    snprintf(context, 64, "%s  ·  %s", item->update ? "Update" : "Base", format ? format + 1 : "Arquivo");
}
static void format_eta(char *output, size_t cap, uint64_t remaining, double rate)
{
    if (rate <= 0.0) {
        snprintf(output, cap, "Calculando…");
        return;
    }
    double estimate = remaining / rate;
    if (estimate >= 86400.0) {
        snprintf(output, cap, "Mais de 24 h");
        return;
    }
    unsigned seconds = (unsigned)estimate + (remaining != 0);
    if (seconds >= 3600)
        snprintf(output, cap, "%u h %02u min", seconds / 3600, (seconds / 60) % 60);
    else
        snprintf(output, cap, "%u min %02u s", seconds / 60, seconds % 60);
}
static int progress(void *opaque, curl_off_t total, curl_off_t now,
                    curl_off_t upload_total, curl_off_t upload_now)
{
    (void)total;
    (void)upload_total;
    (void)upload_now;
    Transfer *transfer = opaque;
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_B) user_cancelled = true;
    if (!appletMainLoop() || user_cancelled) {
        transfer->stopped = true;
        return 1;
    }
    if (transfer->total && transfer->item) {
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
            char downloaded_text[32], total_text[32], rate_text[32];
            char eta[32], volume[105], rate[65], remaining[65], context[64];
            human_size(downloaded_text, sizeof downloaded_text, (double)downloaded, false);
            human_size(total_text, sizeof total_text, (double)transfer->total, false);
            snprintf(volume, sizeof volume, "%s de %s baixados", downloaded_text, total_text);
            uint64_t bytes_left = downloaded < transfer->total ?
                                  (uint64_t)(transfer->total - downloaded) : 0;
            format_eta(eta, sizeof eta, bytes_left, transfer->bytes_per_second);
            if (transfer->bytes_per_second > 0.0)
                human_size(rate_text, sizeof rate_text, transfer->bytes_per_second, true);
            else
                snprintf(rate_text, sizeof rate_text, "Calculando…");
            snprintf(rate, sizeof rate, "Velocidade  %s", rate_text);
            snprintf(remaining, sizeof remaining, "Tempo restante  %s", eta);
            transfer_context(transfer->item, context);
            draw_package_progress("Download", game_name(transfer->item), "Baixando",
                                  context, volume, rate, remaining, percent,
                                  "Cancelar e guardar o parcial");
            transfer->last_draw_time = current_time;
        }
    }
    return 0;
}

static CURLcode transfer_file(const char *url, Transfer *transfer)
{
    char origin[URL_CAP] = "";
    bool private_url = store_catalog_origin(url, origin) || store_file_url(url, store_origin);
    if (private_url && (!*store_token || (*origin && strcmp(origin, store_origin)))) {
        transfer->http_status = 401;
        return CURLE_LOGIN_DENIED;
    }
    if (R_FAILED(socketInitializeDefault())) return CURLE_COULDNT_CONNECT;
    CURL *curl = curl_easy_init();
    CURLcode result = CURLE_FAILED_INIT;
    if (curl) {
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, private_url ? 0L : 1L);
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
        struct curl_slist *headers = NULL;
        if (private_url) {
            char authorization[96];
            snprintf(authorization, sizeof authorization, "Authorization: Bearer %s", store_token);
            headers = curl_slist_append(NULL, authorization);
            memset(authorization, 0, sizeof authorization);
            if (!headers) {
                curl_easy_cleanup(curl);
                socketExit();
                return CURLE_OUT_OF_MEMORY;
            }
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
            transfer->private_request = curl;
        }
        result = curl_easy_perform(curl);
        transfer->private_request = NULL;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &transfer->http_status);
        if (private_url && transfer->http_status == 401) memset(store_token, 0, sizeof store_token);
        if (private_url && result == CURLE_OK &&
            transfer->http_status != (transfer->offset ? 206 : 200))
            result = CURLE_HTTP_RETURNED_ERROR;
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
    }
    socketExit();
    return result;
}

static int compare_local_url(const void *left, const void *right)
{
    const Item *a = left, *b = right;
    int url = strcmp(a->url, b->url);
    return url ? url : strcasecmp(a->title, b->title);
}

static int compare_local_title(const void *left, const void *right)
{
    const Item *a = left, *b = right;
    int by_game = strcasecmp(game_name(a), game_name(b));
    return by_game ? by_game : compare_local_url(a, b);
}
static int compare_base_content(const Item *a, const Item *b)
{
    if (a->size != b->size) return a->size < b->size ? -1 : 1;
    if (a->md5 != b->md5) return a->md5 ? -1 : 1;
    int hash = strcmp(a->hash, b->hash);
    if (hash) return hash;
    const char *a_ext = strrchr(a->file, '.'), *b_ext = strrchr(b->file, '.');
    return strcasecmp(a_ext, b_ext);
}

static int compare_base_pointer(const void *left, const void *right)
{
    const Item *a = *(Item *const *)left, *b = *(Item *const *)right;
    int content = compare_base_content(a, b);
    if (content) return content;
    if ((a->update_index < count) != (b->update_index < count))
        return a->update_index < count ? -1 : 1;
    return (a > b) - (a < b);
}

static void hide_duplicate_bases(void)
{
    if (count < 2) return;
    Item **bases = malloc(count * sizeof *bases);
    if (!bases) return;
    size_t length = 0;
    for (size_t i = 0; i < count; ++i)
        if (!items[i].update && !items[i].addon && title_package(items[i].file))
            bases[length++] = &items[i];
    qsort(bases, length, sizeof *bases, compare_base_pointer);
    for (size_t i = 1; i < length; ++i)
        if (!compare_base_content(bases[i-1], bases[i])) bases[i]->duplicate = true;
    free(bases);
}
static void load_catalog(const char *source)
{
    bool local = local_catalog_mode;
    if (local) {
        Item *replacement = NULL;
        size_t valid_count = 0, capacity = 0, failed_pages = 0;
        for (size_t i = 0; i < local_catalog_count; ++i) {
            char page[256], progress_text[96];
            snprintf(progress_text, sizeof progress_text, "%zu de %zu listas lidas", i, local_catalog_count);
            draw_package_progress("Biblioteca", "Carregando catálogo local", "Lendo listas", NULL,
                                  progress_text, NULL, NULL, (int)(100 * i / local_catalog_count), NULL);
            int length = snprintf(page, sizeof page, "%s/%s", local_catalog_dir, local_catalogs[i].file);
            if (length < 0 || (size_t)length >= sizeof page ||
                !append_local_page(page, &replacement, &valid_count, &capacity))
                ++failed_pages;
        }
        if (!valid_count) {
            free(replacement);
            snprintf(status, sizeof status, "Nenhuma lista local pôde ser carregada.");
            return;
        }
        qsort(replacement, valid_count, sizeof *replacement, compare_local_url);
        size_t unique = 1;
        for (size_t i = 1; i < valid_count; ++i)
            if (strcmp(replacement[unique - 1].url, replacement[i].url))
                replacement[unique++] = replacement[i];
        valid_count = unique;
        qsort(replacement, valid_count, sizeof *replacement, compare_local_title);
        free(items);
        queue_count = queue_next = 0;
        items = replacement;
        count = valid_count;
        link_catalog_updates();
        hide_duplicate_bases();
        snprintf(status, sizeof status, failed_pages ?
                 "Catálogo parcial: %zu arquivos; %zu lista(s) falharam." :
                 "Biblioteca: %zu arquivos em %zu listas.",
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
    char private_origin[URL_CAP];
    bool private_catalog = store_catalog_origin(source, private_origin);
    size_t limit = private_catalog ? STORE_CATALOG_LIMIT : CATALOG_LIMIT;
    Transfer transfer = {.file = file, .remaining = limit};
    result = transfer_file(source, &transfer);
    length = limit - transfer.remaining;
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
            if (capacity > MAX_REMOTE_ITEMS) capacity = MAX_REMOTE_ITEMS;
            if (capacity) replacement = malloc(capacity * sizeof *replacement);
            valid_catalog = !capacity || replacement;
            if (replacement) {
                cJSON_ArrayForEach(entry, list) {
                    if (valid_count == capacity) break;
                    if (read_item(&replacement[valid_count], entry) &&
                        (!private_catalog || store_file_url(replacement[valid_count].url, private_origin)))
                        ++valid_count;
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
        queue_count = queue_next = 0;
        items = replacement;
        count = valid_count;
        link_catalog_updates();
        hide_duplicate_bases();
        snprintf(status, sizeof status, "%zu arquivos com checksum válido.", count);
    } else if (result != CURLE_OK) {
        if (private_catalog && transfer.http_status == 401)
            snprintf(status, sizeof status, "Sessão expirada. Pressione Y para entrar novamente.");
        else snprintf(status, sizeof status, "Catálogo: %s.", curl_easy_strerror(result));
    } else {
        free(replacement);
        snprintf(status, sizeof status, "Catalogo invalido ou memoria insuficiente.");
    }
}

static bool verify_file(const char *path, const Item *item, const char *stage)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    Sha256Context context;
    unsigned char digest[32], buffer[8192];
    char hex[65];
    Md5Context md5_context;
    if (item->md5) md5_init(&md5_context);
    else sha256ContextCreate(&context);
    char transfer[64], expected[32];
    transfer_context(item, transfer);
    human_size(expected, sizeof expected, (double)item->size, false);
    draw_package_progress("Verificação", game_name(item), stage, transfer, "Lendo arquivo no microSD",
                          NULL, NULL, 0, "Cancelar verificação");
    u64 last_draw = armTicksToNs(armGetSystemTick());
    curl_off_t total = 0;
    size_t bytes;
    while ((bytes = fread(buffer, 1, sizeof buffer, file)) != 0) {
        if (item->md5) md5_update(&md5_context, buffer, bytes);
        else sha256ContextUpdate(&context, buffer, bytes);
        total += bytes;
        u64 now = armTicksToNs(armGetSystemTick());
        if (now - last_draw >= 150000000ull || total == item->size) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_B) user_cancelled = true;
            if (user_cancelled || !appletMainLoop()) {
                fclose(file);
                return false;
            }
            char read[32], volume[85];
            human_size(read, sizeof read, (double)total, false);
            snprintf(volume, sizeof volume, "%s de %s verificados", read, expected);
            int percent = total >= item->size ? 100 : (int)(100.0 * total / item->size);
            draw_package_progress("Verificação", game_name(item), stage, transfer, volume,
                                  NULL, NULL, percent, "Cancelar verificação");
            last_draw = now;
        }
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

static FILE *open_partial(const char *path, curl_off_t offset, bool big)
{
    if (!big) return fopen(path, offset ? "ab" : "wb");
    struct stat info;
    if (stat(path, &info)) {
        FsFileSystem *fs = NULL;
        char native_path[FS_MAX_PATH] = {0};
        if (errno != ENOENT || fsdevTranslatePath(path, &fs, native_path) || !fs ||
            R_FAILED(fsFsCreateFile(fs, native_path, 0, FsCreateOption_BigFile))) return NULL;
    }
    return fopen(path, "ab");
}
static void download_paths(const Item *item, char final[256], char partial[256])
{
    snprintf(final, 256, DOWNLOADS "/%s", item->file);
    snprintf(partial, 256, DOWNLOADS "/%s-%s%s.part", item->md5 ? "md5" : "sha256",
             item->hash, item->size > UINT32_MAX ? ".big" : "");
}
typedef struct { bool restore, previous, media; } SleepGuard;

static SleepGuard prevent_auto_sleep(void)
{
    SleepGuard guard = {0};
    if (R_SUCCEEDED(appletIsAutoSleepDisabled(&guard.previous)) &&
        R_SUCCEEDED(appletSetAutoSleepDisabled(true)))
        guard.restore = true;
    else
        guard.media = R_SUCCEEDED(appletSetMediaPlaybackState(true));
    return guard;
}

static void restore_auto_sleep(SleepGuard guard)
{
    if (guard.restore) appletSetAutoSleepDisabled(guard.previous);
    if (guard.media) appletSetMediaPlaybackState(false);
}
static bool download_file(const Item *item)
{
    char final[256], partial[256];
    download_paths(item, final, partial);
    bool big = item->size > UINT32_MAX;
    char context[64];
    transfer_context(item, context);
    struct stat info;
    if (!stat(final, &info)) {
        bool valid = verify_file(final, item, "Verificando arquivo");
        snprintf(status, sizeof status, "%s", valid ?
                 "O arquivo já foi baixado e conferido." : user_cancelled ?
                 "Verificação cancelada. O arquivo foi mantido." : "O arquivo existente não confere com o catálogo.");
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
        draw_package_progress("Download", game_name(item),
                              offset ? "Retomando download" : "Preparando download",
                              context, NULL, NULL, NULL, -1, "Cancelar");
        FILE *file = open_partial(partial, offset, big);
        if (!file) {
            snprintf(status, sizeof status, "Nao foi possivel gravar no microSD.");
            return false;
        }
        setvbuf(file, NULL, _IOFBF, DOWNLOAD_BUFFER_SIZE);
        Transfer transfer = {.file = file, .item = item, .remaining = item->size - offset,
                             .offset = offset, .total = item->size,
                             .last_sample_bytes = offset};
        CURLcode result = transfer_file(item->url, &transfer);
        if (fclose(file) && result == CURLE_OK) result = CURLE_WRITE_ERROR;
        if (transfer.html && !store_file_url(item->url, store_origin)) {
            char confirmed[URL_CAP];
            if (!google_confirmation_url(item->url, confirmed)) {
                snprintf(status, sizeof status,
                         "Google Drive não aceitou o link. Compartilhe como 'qualquer pessoa com o link'; não precisa de senha no Xfoil.");
                return false;
            }
            file = open_partial(partial, offset, big);
            if (!file) {
                snprintf(status, sizeof status, "Nao foi possivel continuar a gravacao no microSD.");
                return false;
            }
            setvbuf(file, NULL, _IOFBF, DOWNLOAD_BUFFER_SIZE);
            transfer = (Transfer){.file = file, .item = item, .remaining = item->size - offset,
                                  .offset = offset, .total = item->size,
                                  .last_sample_bytes = offset};
            result = transfer_file(confirmed, &transfer);
            if (fclose(file) && result == CURLE_OK) result = CURLE_WRITE_ERROR;
        }
        if (result != CURLE_OK || transfer.remaining) {
            if (transfer.http_status == 401 && store_file_url(item->url, store_origin)) {
                snprintf(status, sizeof status, "Sessão expirada. Volte ao catálogo e pressione Y para entrar.");
            } else if (result == CURLE_RANGE_ERROR) {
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
    if (!verify_file(partial, item, "Conferindo checksum")) {
        if (user_cancelled || !appletMainLoop()) {
            snprintf(status, sizeof status, "Verificação cancelada. O arquivo parcial foi mantido.");
        } else {
            remove(partial);
            snprintf(status, sizeof status, "Checksum ou tamanho divergente. Arquivo descartado.");
        }
    } else if (rename(partial, final)) {
        snprintf(status, sizeof status, "Arquivo conferido. Falha ao renomear o parcial.");
    } else {
        snprintf(status, sizeof status, "Arquivo baixado e verificado em downloads/.");
        return true;
    }
    return false;
}

static bool download(const Item *item)
{
    if (queue_running) return download_file(item);
    SleepGuard guard = prevent_auto_sleep();
    bool ok = download_file(item);
    restore_auto_sleep(guard);
    return ok;
}
static void refresh_install_space(void)
{
    for (int i = INST_STORAGE_SD; i <= INST_STORAGE_NAND; ++i) {
        int64_t free_bytes;
        install_free_bytes[i] = installer_ready && installer_free_space((InstStorage)i, &free_bytes) ?
                                free_bytes : -1;
    }
}

static bool require_space(const char *location, uint64_t needed, int64_t free_bytes)
{
    if (free_bytes < 0) {
        snprintf(status, sizeof status, "Não foi possível consultar o espaço livre em %s.", location);
        return false;
    }
    if (needed <= (uint64_t)free_bytes) return true;
    char total[32], available[32];
    human_size(total, sizeof total, (double)needed, false);
    human_size(available, sizeof available, (double)free_bytes, false);
    snprintf(status, sizeof status, "Espaço insuficiente em %s. Precisa de %s e há %s livres.",
             location, total, available);
    return false;
}

static bool preflight_download(const Item *const *packages, size_t count)
{
    uint64_t download_bytes = 0, install_estimate = INST_SPACE_MARGIN;
    for (size_t i = 0; i < count; ++i) {
        const Item *item = packages[i];
        char final[256], partial[256];
        download_paths(item, final, partial);
        struct stat info;
        uint64_t present = 0;
        if (!stat(final, &info) && S_ISREG(info.st_mode) && info.st_size == item->size)
            present = (uint64_t)info.st_size;
        else if (!stat(partial, &info) && S_ISREG(info.st_mode) &&
                 info.st_size > 0 && info.st_size <= item->size)
            present = (uint64_t)info.st_size;
        download_bytes += (uint64_t)item->size - present;
        /* The actual NCA sizes, particularly in NSZ, are checked after downloading. */
        install_estimate += (uint64_t)item->size;
    }
    if (download_bytes) {
        FsFileSystem *fs = NULL;
        char path[FS_MAX_PATH] = {0};
        s64 free_bytes = -1;
        if (fsdevTranslatePath(DOWNLOADS, &fs, path) || !fs ||
            R_FAILED(fsFsGetFreeSpace(fs, path, &free_bytes))) free_bytes = -1;
        if (!require_space("microSD para o download", download_bytes, free_bytes)) return false;
    }
    refresh_install_space();
    return require_space(install_storage == INST_STORAGE_SD ? "microSD" : "emuNAND/NAND",
                         install_estimate + (install_storage == INST_STORAGE_SD ? download_bytes : 0),
                         install_free_bytes[install_storage]);
}

#include "catalog_updates.inc"
typedef struct {
    const Item *item;
    char context[112];
    u64 last_draw, sample_time, sample_bytes;
    double rate;
    const char *last_stage, *last_detail;
} InstallProgressView;

static void install_progress(const char *stage, const char *detail,
                             uint64_t done, uint64_t total, void *user)
{
    InstallProgressView *view = user;
    u64 now = armTicksToNs(armGetSystemTick());
    bool copying = !strcmp(stage, "Copiando");
    bool new_stage = !view->last_stage || strcmp(view->last_stage, stage) ||
                     (!copying && (!view->last_detail || strcmp(view->last_detail, detail)));
    if (!new_stage && now - view->last_draw < 150000000ull) return;
    view->last_draw = now;
    view->last_stage = stage;
    view->last_detail = copying ? NULL : detail;
    if (!view->sample_time) {
        view->sample_time = now;
        view->sample_bytes = done;
    } else if (now - view->sample_time >= 500000000ull) {
        view->rate = (double)(done - view->sample_bytes) * 1e9 / (now - view->sample_time);
        view->sample_time = now;
        view->sample_bytes = done;
    }

    bool cancelable = strcmp(stage, "Registrando") != 0;
    char processed[32], expected[32], volume[105], rate_text[32], rate[65], eta_text[32], eta[65];
    human_size(processed, sizeof processed, (double)done, false);
    human_size(expected, sizeof expected, (double)total, false);
    snprintf(volume, sizeof volume, "%s de %s em conteúdo", processed, expected);
    if (view->rate > 0.0)
        human_size(rate_text, sizeof rate_text, view->rate, true);
    else
        snprintf(rate_text, sizeof rate_text, "Calculando…");
    snprintf(rate, sizeof rate, "Ritmo de processamento  %s", rate_text);
    format_eta(eta_text, sizeof eta_text, total > done ? total - done : 0, view->rate);
    snprintf(eta, sizeof eta, "Tempo de cópia restante  %s", eta_text);
    draw_package_progress("Instalação", game_name(view->item),
                          copying ? "Copiando e verificando conteúdo" : detail, view->context,
                          volume, copying ? rate : "Cópia concluída",
                          copying ? eta : "Finalizando instalação",
                          total ? (int)((double)done / total * 100.0) : -1,
                          cancelable ? "Cancelar instalação" : NULL);
}
static bool install_cancel(void *user)
{
    (void)user;
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_B) user_cancelled = true;
    return user_cancelled || !appletMainLoop();
}

static bool install_selected(void)
{
    if (!installer_ready) {
        snprintf(status, sizeof status, "Serviços de instalação indisponíveis neste ambiente.");
        return false;
    }
    const Item **sequence = pending_packages;
    size_t pending = 0;
    for (size_t i = 0; i < pending_count; ++i)
        if (!item_installed(pending_packages[i])) sequence[pending++] = pending_packages[i];
    pending_count = pending;
    if (!pending) {
        snprintf(status, sizeof status, "O conteúdo selecionado já está instalado.");
        return true;
    }
    char path[256], error[160];
    InstInfo info;
    uint64_t required = INST_SPACE_MARGIN;
    for (size_t i = 0; i < pending; ++i) {
        snprintf(path, sizeof path, DOWNLOADS "/%s", sequence[i]->file);
        draw_package_progress("Instalação", game_name(sequence[i]), "Conferindo pacote", NULL, NULL, NULL, NULL, -1, NULL);
        if (!installer_inspect(path, &info, error, sizeof error)) {
            snprintf(status, sizeof status, "%s", error);
            return false;
        }
        if (info.nca_bytes > UINT64_MAX - required) {
            snprintf(status, sizeof status, "O tamanho de instalação é inválido.");
            return false;
        }
        required += info.nca_bytes;
    }
    refresh_install_space();
    if (!require_space(install_storage == INST_STORAGE_SD ? "microSD" : "emuNAND/NAND",
                       required, install_free_bytes[install_storage]))
        return false;
    bool changed = false, cleaned = true;
    for (size_t i = 0; i < pending; ++i) {
        snprintf(path, sizeof path, DOWNLOADS "/%s", sequence[i]->file);
        InstResult result;
        InstallProgressView view = { .item = sequence[i] };
        const char *destination = install_storage == INST_STORAGE_SD ? "microSD" : "emuNAND/NAND";
        const char *package = sequence[i]->addon ? "DLC" : sequence[i]->update ? "Update" : "Base";
        const char *format = strrchr(sequence[i]->file, '.');
        snprintf(view.context, sizeof view.context, "%s  ·  %zu de %zu  ·  %s  ·  %s",
                 destination, i + 1, pending, package, format ? format + 1 : "");
        draw_package_progress("Instalação", game_name(view.item), "Preparando instalação",
                              view.context, NULL, NULL, NULL, -1, "Cancelar instalação");
        if (!installer_install(path, install_storage, install_progress, install_cancel, &view,
                               &result, error, sizeof error)) {
            snprintf(status, sizeof status, "%s%.134s", i ? "Base instalada. " : "", error);
            refresh_install_space();
            return false;
        }
        remember_installed(sequence[i], &result);
        changed |= !result.already_installed;
        if (queue_running && remove(path) && errno != ENOENT) cleaned = false;
    }
    if (!queue_running) {
        for (size_t i = 0; i < pending; ++i) {
            snprintf(path, sizeof path, DOWNLOADS "/%s", sequence[i]->file);
            if (remove(path) && errno != ENOENT) cleaned = false;
        }
    }
    snprintf(status, sizeof status, "%s", !changed ? "O conteúdo selecionado já estava instalado." : cleaned ? "Instalação concluída." : "Instalado. O download ficou no microSD.");
    refresh_install_space();
    return true;
}

static void log_queue_failure(FILE *log, const Item *package, const char *stage)
{
    if (!log) return;
    fprintf(log, "%s | %s | %s\n", package->file, stage, status);
    fflush(log);
}

static bool process_queue_game(QueueRow *row, FILE *log)
{
    if (!prepare_selection(row->item)) {
        if (!selection_satisfied) log_queue_failure(log, row->item, "Selecionar conteúdo");
        return selection_satisfied;
    }
    const Item **plan = pending_packages;
    size_t length = pending_count;
    bool complete = true;
    for (size_t i = 0; i < length && appletMainLoop() && !user_cancelled; ++i) {
        const Item *package = plan[i];
        const char *kind = package->addon ? "DLC" : package->update ? "Update" : "Base";
        row->state = QUEUE_DOWNLOAD;
        const char *failure = "Verificar espaço";
        bool ok = preflight_download(&package, 1);
        if (ok) {
            failure = "Baixar e conferir";
            ok = download(package);
        }
        if (ok) {
            row->state = QUEUE_INSTALL;
            failure = "Instalar";
            pending_packages = &package;
            pending_count = 1;
            ok = install_selected();
            pending_packages = plan;
            pending_count = length;
        }
        if (!ok) {
            if (user_cancelled || !appletMainLoop()) break;
            if (complete)
                snprintf(row->error, sizeof row->error, "%s · %s: %.104s", kind, failure, status);
            log_queue_failure(log, package, failure);
            complete = false;
            if (!package->addon && !package->update) break;
        }
    }
    if (!complete && row->error[0]) snprintf(status, sizeof status, "%s", row->error);
    return complete;
}
static int compare_queue_order(const void *left, const void *right)
{
    const QueueRow *a = left, *b = right;
    return (a->item->queue_order > b->item->queue_order) -
           (a->item->queue_order < b->item->queue_order);
}

static void run_queue(void)
{
    queue_rows = calloc(queue_count, sizeof *queue_rows);
    if (!queue_rows) {
        snprintf(status, sizeof status, "Memória insuficiente para abrir a fila.");
        return;
    }
    queue_length = queue_current = queue_done = queue_errors = 0;
    for (size_t i = 0; i < count; ++i)
        if (items[i].queue_order) queue_rows[queue_length++].item = &items[i];
    qsort(queue_rows, queue_length, sizeof *queue_rows, compare_queue_order);
    include_base = include_update = include_dlc = true;
    queue_running = true;
    user_cancelled = false;
    SleepGuard guard = prevent_auto_sleep();
    FILE *log = fopen(DATA "/diagnostico-fila.txt", "w");
    for (size_t i = 0; i < queue_length && appletMainLoop(); ++i) {
        queue_current = i;
        QueueRow *row = &queue_rows[i];
        Item *item = row->item;
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B) {
            user_cancelled = true;
            row->state = QUEUE_PAUSED;
            break;
        }
        row->state = QUEUE_DOWNLOAD;
        draw_package_progress("Fila", game_name(item), "Preparando download", NULL,
                              NULL, NULL, NULL, -1, "Pausar fila");
        bool ok = process_queue_game(row, log);
        if (user_cancelled || !appletMainLoop()) {
            row->state = QUEUE_PAUSED;
            break;
        }
        if (ok) {
            row->state = QUEUE_DONE;
            ++queue_done;
            item->queue_order = 0;
            --queue_count;
        } else {
            row->state = QUEUE_ERROR;
            snprintf(row->error, sizeof row->error, "%s", status);
            ++queue_errors;
        }
    }
    if (log) fclose(log);
    restore_auto_sleep(guard);
    queue_running = false;
    bool paused = user_cancelled;
    user_cancelled = false;
    if (!queue_count) queue_next = 0;
    snprintf(status, sizeof status, "%s %zu instalado(s) · %zu erro(s) · %zu na fila.",
             paused ? "Fila pausada." : "Fila finalizada.", queue_done, queue_errors, queue_count);
    char summary[160];
    snprintf(summary, sizeof summary, "%s", status);
    while (appletMainLoop()) {
        const char *detail = queue_rows[queue_current].state == QUEUE_ERROR ?
                             queue_rows[queue_current].error : summary;
        draw_package_progress("Resumo da fila", game_name(queue_rows[queue_current].item),
                              paused ? "Fila pausada" : "Fila finalizada", detail,
                              NULL, NULL, NULL, -1, "Voltar ao catálogo");
        padUpdate(&pad);
        u64 buttons = padGetButtonsDown(&pad);
        if (buttons & (HidNpadButton_B | HidNpadButton_A)) break;
        if ((buttons & HidNpadButton_AnyUp) && queue_current) --queue_current;
        if ((buttons & HidNpadButton_AnyDown) && queue_current + 1 < queue_length) ++queue_current;
        svcSleepThread(16000000);
    }
    free(queue_rows);
    queue_rows = NULL;
    queue_length = 0;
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

#include "store_login.inc"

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

static Result removable_title(u64 id, bool *eligible)
{
    *eligible = false;
    if ((id >> 48) != 0x0100 || (id & 0xFFF) || id < 0x0100000000010000ULL)
        return 0;
    NsApplicationContentMetaStatus entries[16];
    for (s32 offset = 0;;) {
        s32 count = 0;
        Result rc = nsListApplicationContentMetaStatus(id, offset, entries, 16, &count);
        if (R_FAILED(rc)) return rc;
        if (count < 0 || count > 16) return MAKERESULT(Module_Libnx, LibnxError_BadInput);
        for (s32 i = 0; i < count; ++i)
            if (entries[i].meta_type == NcmContentMetaType_Application &&
                (entries[i].storageID == NcmStorageId_SdCard ||
                 entries[i].storageID == NcmStorageId_BuiltInUser)) {
                *eligible = true;
                return 0;
            }
        if (count < 16 || offset > INT32_MAX - count) return 0;
        offset += count;
    }
}

static void manage_installed(void)
{
    s32 offset = 0;
    bool confirm = false, refresh = true, eligible = false;
    char name[513] = "", notice[100] = "";
    NsApplicationRecord entry = {0};
    NsApplicationControlData *control = malloc(sizeof *control);
    if (!control) {
        snprintf(status, sizeof status, "Memória insuficiente para consultar os instalados.");
        return;
    }
    while (appletMainLoop()) {
        if (refresh) {
            s32 count = 0;
            eligible = false;
            name[0] = 0;
            Result rc = nsListApplicationRecord(&entry, 1, offset, &count);
            if (R_SUCCEEDED(rc) && !count && offset) {
                --offset;
                rc = nsListApplicationRecord(&entry, 1, offset, &count);
            }
            if (R_FAILED(rc)) {
                snprintf(notice, sizeof notice, "Falha ao listar títulos (0x%X).", (unsigned)rc);
                entry.application_id = 0;
            } else if (count != 1) {
                entry.application_id = 0;
            } else {
                NacpLanguageEntry *language = NULL;
                u64 size = 0;
                if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage,
                        entry.application_id, control, sizeof *control, &size)) &&
                    size >= sizeof control->nacp &&
                    R_SUCCEEDED(nacpGetLanguageEntry(&control->nacp, &language)) && language)
                    snprintf(name, sizeof name, "%.512s", language->name);
                rc = removable_title(entry.application_id, &eligible);
                if (R_FAILED(rc))
                    snprintf(notice, sizeof notice, "Falha ao consultar conteúdo (0x%X).", (unsigned)rc);
            }
            refresh = false;
        }
        draw_installed(name, entry.application_id, offset, eligible, confirm, notice);
        padUpdate(&pad);
        u64 buttons = padGetButtonsDown(&pad);
        if (buttons & HidNpadButton_B) {
            if (!confirm) break;
            confirm = false;
        } else if (confirm && (buttons & HidNpadButton_X)) {
            bool still_eligible = false;
            Result rc = removable_title(entry.application_id, &still_eligible);
            if (R_SUCCEEDED(rc) && still_eligible) rc = nsDeleteApplicationCompletely(entry.application_id);
            if (R_FAILED(rc))
                snprintf(notice, sizeof notice, "Falha ao desinstalar (0x%X).", (unsigned)rc);
            else
                snprintf(notice, sizeof notice, "%s", still_eligible ?
                         "Título desinstalado." : "O título já está indisponível para remoção.");
            confirm = false;
            refresh = true;
        } else if (!confirm && eligible && (buttons & HidNpadButton_A)) {
            confirm = true;
            notice[0] = 0;
        } else if (!confirm && entry.application_id) {
            if ((buttons & HidNpadButton_AnyUp) && offset > 0) {
                --offset;
                refresh = true;
            } else if ((buttons & HidNpadButton_AnyDown) && offset < INT32_MAX - 1) {
                ++offset;
                refresh = true;
            }
            if (refresh) notice[0] = 0;
        }
        svcSleepThread(16000000);
    }
    free(control);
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
    mkdir(DATA "/installed", 0777);
    clear_expired_partials();
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        draw_task("Falha ao iniciar a conexão", "O Xfoil não conseguiu inicializar o HTTPS.", "+", "Sair");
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
    installer_ready = installer_init();
    load_local_index();
    size_t selected = 0, server = 0, matches = 0, visible_capacity = 0;
    size_t *visible = NULL;
    bool confirm = false, ready = false, redraw = true, refresh_matches = true;
    while (appletMainLoop()) {
        if (refresh_matches && count > visible_capacity) {
            size_t *resized = realloc(visible, count * sizeof *visible);
            if (resized) {
                visible = resized;
                visible_capacity = count;
            } else {
                snprintf(status, sizeof status, "Memória insuficiente para exibir o catálogo.");
                free(items);
                queue_count = queue_next = 0;
                items = NULL;
                count = 0;
            }
        }
        if (refresh_matches) {
            matches = 0;
            for (size_t i = 0; i < count; ++i) {
                const Item *item = &items[i];
                if (item->update || item->addon || item->duplicate) continue;
                const Item *update = item->update_index < count ? &items[item->update_index] : NULL;
                if (contains(item->title, filter) || contains(item->game, filter) ||
                    (update && (contains(update->title, filter) || contains(update->game, filter))))
                    visible[matches++] = i;
            }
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
        if (confirm && !ready && matches &&
            (buttons & (HidNpadButton_AnyUp | HidNpadButton_AnyDown | HidNpadButton_X))) {
            const Item *base = &items[visible[selected]];
            if (buttons & HidNpadButton_AnyUp) content_focus = (content_focus + 2) % 3;
            if (buttons & HidNpadButton_AnyDown) content_focus = (content_focus + 1) % 3;
            if (buttons & HidNpadButton_X) {
                if (content_focus == 0) include_base = !include_base;
                if (content_focus == 1 && base->update_index < count) include_update = !include_update;
                if (content_focus == 2) {
                    for (size_t i = 0; i < count; ++i)
                        if (belongs_dlc(base, &items[i])) { include_dlc = !include_dlc; break; }
                }
            }
            status[0] = 0;
            redraw = true;
            continue;
        }
        if (confirm && matches && (buttons & HidNpadButton_ZR)) {
            install_storage = install_storage == INST_STORAGE_SD ? INST_STORAGE_NAND : INST_STORAGE_SD;
            refresh_install_space();
            redraw = true;
            continue;
        }
        if (confirm && matches && (buttons & HidNpadButton_A)) {
            const Item *item = &items[visible[selected]];
            if (ready) {
                user_cancelled = false;
                if (install_selected()) {
                    ready = false;
                    confirm = false;
                }
            } else {
                user_cancelled = false;
                ready = download_selected(item) && title_package(item->file);
                if (ready) refresh_install_space();
            }
        } else if (!confirm) {
            if ((buttons & HidNpadButton_L) && matches && title_package(items[visible[selected]].file)) {
                Item *item = &items[visible[selected]];
                if (item->queue_order) {
                    item->queue_order = 0;
                    --queue_count;
                } else {
                    item->queue_order = ++queue_next;
                    ++queue_count;
                }
                status[0] = 0;
                redraw = true;
                continue;
            }
            if ((buttons & HidNpadButton_ZR) && queue_count) {
                run_queue();
                redraw = true;
                continue;
            }
            if (buttons & HidNpadButton_ZL) {
                if (installer_ready) manage_installed();
                else snprintf(status, sizeof status, "Serviço de títulos indisponível.");
                redraw = true;
                continue;
            }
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
                queue_count = queue_next = 0;
                items = NULL;
                count = 0;
                refresh_matches = true;
                filter[0] = 0;
                snprintf(status, sizeof status, "%s", local_catalog_mode ?
                         "Pressione Y para carregar todas as listas juntas." :
                         "Pressione Y para carregar este catálogo.");
            }
            if (matches > ROWS && (buttons & HidNpadButton_Left)) {
                size_t page = selected / ROWS;
                selected = page ? (page - 1) * ROWS : ((matches - 1) / ROWS) * ROWS;
            } else if (matches > ROWS && (buttons & HidNpadButton_Right)) {
                size_t next = (selected / ROWS + 1) * ROWS;
                selected = next < matches ? next : 0;
            }
            if ((buttons & HidNpadButton_AnyDown) && selected + 1 < matches) ++selected;
            if ((buttons & HidNpadButton_AnyUp) && selected) --selected;
            if ((buttons & HidNpadButton_A) && matches && count) {
                confirm = true;
                include_base = include_update = include_dlc = true;
                content_focus = 0;
                refresh_install_space();
                status[0] = 0;
            }
            if ((buttons & HidNpadButton_Minus) && keyboard(filter, sizeof filter, "Buscar jogo ou arquivo"))
                refresh_matches = true;
            if (buttons & HidNpadButton_X) {
                bool was_local = local_catalog_mode;
                local_catalog_mode = false;
                char address[URL_CAP];
                memcpy(address, sources[server], sizeof address);
                if (keyboard(address, sizeof address, "URL HTTPS do catálogo. Loja privada termina em /api/catalog")) {
                    if (!https_url(address)) {
                        snprintf(status, sizeof status, "URL HTTPS invalida.");
                        local_catalog_mode = was_local;
                    } else {
                        memcpy(sources[server], address, sizeof address);
                        free(items);
                        queue_count = queue_next = 0;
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
                    draw_task("Carregando biblioteca", "Reunindo as listas do microSD.", NULL, NULL);
                    load_catalog(NULL);
                    refresh_matches = true;
                } else if (https_url(sources[server])) {
                    char origin[URL_CAP];
                    if (store_catalog_origin(sources[server], origin) && !store_sign_in(sources[server])) {
                        redraw = true;
                        continue;
                    }
                    draw_task("Carregando catálogo", "Consultando a fonte selecionada.", "B", "Cancelar");
                    user_cancelled = false;
                    load_catalog(sources[server]);
                    refresh_matches = true;
                } else snprintf(status, sizeof status, "Informe primeiro um servidor HTTPS com X.");
            }
        }
        redraw |= buttons != 0;
        svcSleepThread(16000000);
    }
    free(items);
    queue_count = queue_next = 0;
    free(visible);
    free(pending_packages);
    wipe_secret(store_token, sizeof store_token);
    installer_exit();
    curl_global_cleanup();
    framebufferClose(&display);
    return 0;
}
