#define UI_WIDTH 1280
#define UI_HEIGHT 720
#define ROWS 8
typedef uint32_t Color;
typedef struct { uint32_t *pixels; unsigned stride; } Surface;
typedef struct { uint32_t offset; int8_t left, top; uint8_t width, height, advance; } Glyph;

#include "ui_assets.inc"

enum { SMALL, BODY, LABEL, SUBTITLE, TITLE };
static const Glyph *const glyphs[] = { glyphs_0, glyphs_1, glyphs_2, glyphs_3, glyphs_4 };
static const uint8_t *const masks[] = { pixels_0, pixels_1, pixels_2, pixels_3, pixels_4 };
static const int line_height[] = { 21, 25, 29, 39, 55 };

#define RGB(r,g,b) (0xff000000u | ((unsigned)(b) << 16) | ((unsigned)(g) << 8) | (unsigned)(r))
static void fill(Surface s, int x, int y, int width, int height, Color color)
{
    for (int row = 0; row < height; ++row) {
        uint32_t *dest = s.pixels + (y + row) * s.stride + x;
        for (int col = 0; col < width; ++col)
            dest[col] = color;
    }
}

static void rounded(Surface s, int x, int y, int width, int height, Color color)
{
    static const int corners[] = { 7, 5, 3, 2, 2, 1, 1 };
    for (int row = 0; row < 7; ++row) {
        int inset = corners[row];
        fill(s, x + inset, y + row, width - inset * 2, 1, color);
        fill(s, x + inset, y + height - 1 - row, width - inset * 2, 1, color);
    }
    fill(s, x, y + 7, width, height - 14, color);
}

static void box(Surface s, int x, int y, int w, int h, Color edge, Color face)
{
    rounded(s, x, y, w, h, edge);
    rounded(s, x + 1, y + 1, w - 2, h - 2, face);
}

static const Glyph *next_glyph(int face, const char **cursor)
{
    const unsigned char *s = (const unsigned char *)*cursor;
    unsigned c = *s++;
    if (c >= 0xc2 && c <= 0xf4) {
        int tail = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        c &= 0x7f >> (tail + 1);
        while (tail && (*s & 0xc0) == 0x80) {
            c = (c << 6) | (*s++ & 0x3f);
            --tail;
        }
        if (tail)
            c = '?';
    }
    *cursor = (const char *)s;
    unsigned index = '?' - 32;
    if (c >= 32 && c <= 126)
        index = c - 32;
    else if (c >= 160 && c <= 255)
        index = c - 65;
    else if (c == 0x2026)
        index = 191;
    else if (c == 0x2014)
        index = 192;
    else if (c == 0x2191 || c == 0x2193)
        index = 193 + (c == 0x2193);
    return &glyphs[face][index];
}

static int measure(int face, const char *text)
{
    int width = 0;
    while (*text)
        width += next_glyph(face, &text)->advance;
    return width;
}

static void draw_glyph(Surface s, int x, int y, int face, const Glyph *g, Color color)
{
    const uint8_t *data = masks[face] + g->offset;
    for (unsigned row = 0; row < g->height; ++row) {
        int gy = y + g->top + (int)row;
        if (gy < 0 || gy >= UI_HEIGHT)
            continue;
        for (unsigned col = 0; col < g->width; ++col) {
            int gx = x + g->left + (int)col;
            if (gx < 0 || gx >= UI_WIDTH)
                continue;
            unsigned n = row * g->width + col;
            unsigned a = (data[n / 2] >> (n % 2 ? 0 : 4)) & 15;
            if (!a)
                continue;
            uint32_t *pixel = &s.pixels[gy * s.stride + gx];
            uint32_t result = 0xff000000u;
            for (unsigned shift = 0; shift <= 16; shift += 8) {
                unsigned src = (color >> shift) & 255, dst = (*pixel >> shift) & 255;
                result |= ((src * a + dst * (15 - a) + 7) / 15) << shift;
            }
            *pixel = result;
        }
    }
}

static void text(Surface s, int x, int y, int width, int face, Color color, const char *value)
{
    const Glyph *ellipsis = &glyphs[face][191];
    bool clip = measure(face, value) > width;
    int limit = x + width - (clip ? ellipsis->advance : 0);
    while (*value) {
        const Glyph *g = next_glyph(face, &value);
        if (x + g->advance > limit)
            break;
        draw_glyph(s, x, y, face, g, color);
        x += g->advance;
    }
    if (clip)
        draw_glyph(s, x, y, face, ellipsis, color);
}

static void paragraph(Surface s, int x, int y, int width, int face, Color color,
                      const char *value, unsigned lines)
{
    while (*value && lines) {
        char line[256];
        const char *end = value, *space = NULL;
        int remaining = width;
        while (*end && *end != '\n') {
            const char *next = end;
            remaining -= next_glyph(face, &next)->advance;
            if (remaining < 0 || (size_t)(next - value) >= sizeof(line))
                break;
            if (*end == ' ')
                space = end;
            end = next;
        }
        if (lines == 1 || end == value) {
            text(s, x, y, width, face, color, value);
            return;
        }
        if (*end && *end != ' ' && *end != '\n' && space)
            end = space;
        size_t length = end - value;
        memcpy(line, value, length);
        line[length] = '\0';
        text(s, x, y, width, face, color, line);
        value = end;
        while (*value == ' ' || *value == '\n')
            ++value;
        y += line_height[face] + 7;
        --lines;
    }
}

static Framebuffer display;
static const Color canvas = RGB(0,0,0), shelf = RGB(13,13,13), tile = RGB(22,22,22);
static const Color edge = RGB(70,57,18), bright = RGB(250,250,250), quiet = RGB(174,174,174);
static const Color gold = RGB(255,203,48), gold_tint = RGB(54,42,8), soft_gold = RGB(255,224,145);

static void right_text(Surface s, int right, int y, int width, int face, Color color, const char *value)
{
    int actual = measure(face, value);
    text(s, right - (actual < width ? actual : width), y, width, face, color, value);
}

static void key_hint(Surface s, int *x, const char *key, const char *label, bool primary)
{
    int key_width = measure(SMALL, key) + 22;
    int label_width = measure(SMALL, label);
    int width = key_width + label_width + 32;
    box(s, *x, 664, width, 42, primary ? gold : edge, primary ? gold : tile);
    box(s, *x + 6, 671, key_width, 28, primary ? gold_tint : gold, primary ? gold_tint : gold);
    text(s, *x + 17, 674, key_width - 10, SMALL, primary ? gold : canvas, key);
    text(s, *x + key_width + 16, 674, label_width + 2, SMALL, primary ? canvas : bright, label);
    *x += width + 12;
}

static Surface begin_hud(const char *section)
{
    u32 stride;
    uint32_t *pixels = framebufferBegin(&display, &stride);
    Surface s = { pixels, stride / sizeof *pixels };
    fill(s, 0, 0, UI_WIDTH, UI_HEIGHT, canvas);
    fill(s, 0, 0, UI_WIDTH, 96, shelf);
    fill(s, 0, 0, UI_WIDTH, 3, gold);
    fill(s, 0, 95, UI_WIDTH, 1, edge);
    fill(s, 0, 650, UI_WIDTH, 70, shelf);
    fill(s, 0, 650, UI_WIDTH, 2, edge);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            unsigned n = (y * 64 + x) * 3;
            s.pixels[(17 + y) * s.stride + 42 + x] =
                RGB(brand_icon[n], brand_icon[n + 1], brand_icon[n + 2]);
        }
    text(s, 122, 29, 340, SUBTITLE, bright, "Xfoil");
    right_text(s, 1236, 18, 530, LABEL, gold, section);
    right_text(s, 1236, 55, 530, SMALL, quiet, APP_VERSION);
    return s;
}

static void draw_installed(const char *name, u64 id, s32 offset, bool eligible,
                           bool confirm, const char *notice)
{
    Surface s = begin_hud(confirm ? "Confirmar remoção" : "Instalados");
    box(s, 42, 122, 1196, 462, edge, shelf);
    char position[48];
    snprintf(position, sizeof position, "Título %ld", (long)offset + 1);
    if (id && !confirm) right_text(s, 1200, 150, 240, SMALL, quiet, position);
    const char *title = id ? (name[0] ? name : "Título sem nome") : "Nenhum título disponível";
    paragraph(s, 76, 182, 1122, SUBTITLE, bright, title, 2);
    if (id) {
        char identifier[48];
        snprintf(identifier, sizeof identifier, "ID do título  %016llX", (unsigned long long)id);
        text(s, 76, 285, 1120, SMALL, quiet, identifier);
    }
    if (confirm) {
        box(s, 76, 342, 1128, 94, gold, gold_tint);
        text(s, 100, 361, 1080, LABEL, gold, "Remover este jogo?");
        text(s, 100, 401, 1080, SMALL, bright, "A remoção inclui os updates e DLCs instalados.");
    } else if (id && !eligible && !notice[0]) {
        text(s, 76, 342, 1120, BODY, quiet, "Remoção indisponível para este título.");
    }
    if (notice[0]) paragraph(s, 76, 468, 1120, BODY, gold, notice, 2);
    int x = 42;
    if (confirm) key_hint(s, &x, "X", "Confirmar remoção", true);
    else if (eligible) key_hint(s, &x, "A", "Desinstalar", true);
    if (!confirm && id) key_hint(s, &x, "D-Pad", "Navegar", false);
    key_hint(s, &x, "B", confirm ? "Cancelar" : "Voltar", false);
    framebufferEnd(&display);
}

static void draw_task(const char *title, const char *message, const char *key, const char *action)
{
    Surface s = begin_hud("Catálogo");
    box(s, 42, 122, 1196, 462, edge, shelf);
    fill(s, 76, 180, 48, 3, gold);
    paragraph(s, 76, 208, 1120, SUBTITLE, bright, title, 2);
    paragraph(s, 76, 315, 1120, BODY, quiet, message, 3);
    if (key) {
        int x = 42;
        key_hint(s, &x, key, action, true);
    }
    framebufferEnd(&display);
}

static void draw_queue_panel(Surface s)
{
    static const char *const labels[] = {
        "Na fila", "Baixando", "Instalando", "Instalado", "Erro", "Pausado"
    };
    const Color success = RGB(132, 223, 156), failure = RGB(255, 123, 115);
    box(s, 787, 122, 451, 462, edge, shelf);
    char title[85];
    snprintf(title, sizeof title, "%zu/%zu processados · %zu erros",
             queue_done + queue_errors, queue_length, queue_errors);
    text(s, 807, 143, 408, BODY, gold, title);
    size_t first = queue_current < 4 ? 0 : queue_current - 4;
    if (queue_length > 8 && first > queue_length - 8) first = queue_length - 8;
    for (size_t i = first; i < queue_length && i - first < 8; ++i) {
        const QueueRow *row = &queue_rows[i];
        int y = 181 + (int)(i - first) * 46;
        bool active = i == queue_current;
        Color ink = row->state == QUEUE_ERROR ? failure : row->state == QUEUE_DONE ? success :
                    row->state == QUEUE_WAITING ? quiet : gold;
        box(s, 802, y, 421, 41, active ? gold : shelf, active ? gold_tint : tile);
        text(s, 815, y + 10, 109, SMALL, ink, labels[row->state]);
        text(s, 930, y + 10, 279, SMALL, bright, game_name(row->item));
    }
    if (queue_length > 8) {
        snprintf(title, sizeof title, "%zu-%zu de %zu", first + 1,
                 first + 8 < queue_length ? first + 8 : queue_length, queue_length);
        right_text(s, 1210, 553, 375, SMALL, quiet, title);
    }
}
static void draw_package_progress(const char *section, const char *game, const char *stage,
                                  const char *context, const char *volume, const char *rate,
                                  const char *eta, int percent, const char *cancel_label)
{
    if (queue_rows && queue_length) {
        Surface s = begin_hud(section);
        box(s, 42, 122, 725, 462, edge, shelf);
        paragraph(s, 72, 155, 665, SUBTITLE, bright, game, 2);
        text(s, 72, 260, 665, LABEL, gold, stage);
        if (context && context[0]) paragraph(s, 72, 305, 665, SMALL, quiet, context, 2);
        if (percent >= 0) {
            if (percent > 100) percent = 100;
            char label[24];
            snprintf(label, sizeof label, "%d%%", percent);
            if (volume) text(s, 72, 368, 515, BODY, bright, volume);
            right_text(s, 737, 353, 145, SUBTITLE, gold, label);
            rounded(s, 72, 410, 665, 24, tile);
            int progress_width = percent * 665 / 100;
            if (progress_width >= 16) rounded(s, 72, 410, progress_width, 24, gold);
            else if (progress_width) fill(s, 77, 417, progress_width, 10, gold);
            if (rate) text(s, 72, 466, 665, BODY, bright, rate);
            if (eta) text(s, 72, 510, 665, BODY, bright, eta);
        }
        draw_queue_panel(s);
        if (cancel_label) {
            int x = 42;
            key_hint(s, &x, "B", cancel_label, false);
            if (!queue_running) key_hint(s, &x, "D-Pad", "Percorrer resultados", false);
        }
        framebufferEnd(&display);
        return;
    }
    Surface s = begin_hud(section);
    box(s, 42, 122, 1196, 462, edge, shelf);
    paragraph(s, 76, 155, 1120, SUBTITLE, bright, game, 2);
    text(s, 76, 258, 1120, LABEL, gold, stage);
    if (context && context[0]) text(s, 76, 306, 1120, SMALL, quiet, context);
    if (percent >= 0) {
        if (percent > 100) percent = 100;
        char label[24];
        snprintf(label, sizeof label, "%d%%", percent);
        if (volume) text(s, 76, 367, 920, BODY, bright, volume);
        right_text(s, 1204, 352, 168, SUBTITLE, gold, label);
        rounded(s, 76, 410, 1128, 24, tile);
        int progress_width = percent * 1128 / 100;
        if (progress_width >= 16) rounded(s, 76, 410, progress_width, 24, gold);
        else if (progress_width > 0) fill(s, 81, 417, progress_width, 10, gold);
        if (rate) {
            box(s, 76, 468, 554, 68, edge, tile);
            text(s, 97, 490, 512, BODY, bright, rate);
        }
        if (eta) {
            box(s, 650, 468, 554, 68, edge, tile);
            text(s, 671, 490, 512, BODY, bright, eta);
        }
    }
    if (cancel_label) {
        int x = 42;
        key_hint(s, &x, "B", cancel_label, false);
    }
    framebufferEnd(&display);
}

static void human_size(char *output, size_t capacity, double bytes, bool per_second)
{
    static const char *units[] = { "B", "KB", "MB", "GB", "TB" };
    unsigned unit = 0;
    while (bytes >= 1000.0 && unit < 4) {
        bytes /= 1000.0;
        ++unit;
    }
    snprintf(output, capacity, "%.1f %s%s", bytes, units[unit], per_second ? "/s" : "");
}

static void storage_row(Surface s, int y, InstStorage storage, const char *label)
{
    bool selected = install_storage == storage;
    char space[48];
    int64_t bytes = install_free_bytes[storage];
    if (bytes >= 0) human_size(space, sizeof space, (double)bytes, false);
    else snprintf(space, sizeof space, "Indisponível");
    box(s, 800, y, 412, 84, selected ? gold : edge, selected ? gold_tint : tile);
    if (selected) fill(s, 805, y + 14, 3, 56, gold);
    text(s, 820, y + 12, 260, BODY, selected ? gold : bright, label);
    if (selected) right_text(s, 1192, y + 15, 118, SMALL, gold, "Selecionado");
    text(s, 820, y + 48, 130, SMALL, quiet, "Espaço livre");
    right_text(s, 1192, y + 46, 225, BODY, bright, space);
}

static void content_check(Surface s, int y, const char *label, bool available, bool checked, bool focus)
{
    Color ink = available ? (checked ? gold : bright) : quiet;
    box(s, 70, y, 654, 42, focus ? gold : edge, checked && available ? gold_tint : tile);
    box(s, 84, y + 10, 21, 21, ink, checked && available ? gold : shelf);
    if (checked && available) {
        fill(s, 89, y + 19, 6, 3, canvas);
        fill(s, 93, y + 16, 8, 3, canvas);
    }
    text(s, 118, y + 10, 582, SMALL, ink, label);
    if (!available) {
        int width = measure(SMALL, label);
        if (width > 582) width = 582;
        fill(s, 118, y + 21, width, 2, quiet);
    }
}
static void draw_details(Surface s, const Item *item, bool ready)
{
    const Item *base, *update;
    bool paired = find_download_pair(item, &base, &update);
    bool show_base = include_base, show_update = paired && include_update;
    size_t dlcs = 0;
    double dlc_bytes = 0;
    for (size_t i = 0; i < count; ++i)
        if (belongs_dlc(base, &items[i])) { ++dlcs; dlc_bytes += (double)items[i].size; }
    bool show_dlc = dlcs && include_dlc;
    double bytes = (show_base ? (double)base->size : 0) +
                   (show_update ? (double)update->size : 0) + (show_dlc ? dlc_bytes : 0);
    if (ready) {
        bytes = 0;
        show_base = show_update = show_dlc = false;
        for (size_t i = 0; i < pending_count; ++i) {
            const Item *item = pending_packages[i];
            bytes += (double)item->size;
            if (item == base) show_base = true;
            else if (item == update) show_update = true;
            else show_dlc = true;
        }
    }
    char size[48];
    human_size(size, sizeof size, bytes, false);

    paragraph(s, 42, 118, 1196, SUBTITLE, bright, game_name(item), 2);
    box(s, 42, 226, 710, 355, edge, shelf);
    box(s, 774, 226, 464, 355, edge, shelf);
    text(s, 70, 251, 650, LABEL, gold, "Conteúdo");
    text(s, 800, 251, 410, LABEL, gold, "Destino da instalação");

    char dlc_label[36];
    if (dlcs) snprintf(dlc_label, sizeof dlc_label, "DLCs (%zu)", dlcs);
    else snprintf(dlc_label, sizeof dlc_label, "DLCs");
    content_check(s, 292, "Base", true, show_base, !ready && content_focus == 0);
    content_check(s, 341, "Update", paired, show_update, !ready && content_focus == 1);
    content_check(s, 390, dlc_label, dlcs != 0, show_dlc, !ready && content_focus == 2);
    if (!ready) text(s, 70, 445, 650, SMALL, quiet, "Cima/baixo para escolher · X para marcar");
    fill(s, 70, 479, 654, 1, edge);
    text(s, 70, 498, 342, BODY, quiet, ready ? "Tamanho conferido" : "Tamanho do download");
    right_text(s, 724, 488, 345, SUBTITLE, bright, size);
    if (item->requirement[0])
        text(s, 70, 544, 650, SMALL, quiet, item->requirement);
    storage_row(s, 299, INST_STORAGE_SD, "Cartão microSD");
    storage_row(s, 396, INST_STORAGE_NAND, "emuNAND/NAND");
    text(s, 800, 522, 412, SMALL, quiet, "Os downloads ficam no microSD.");
}

static void draw_catalog(Surface s, size_t server, size_t selected, const size_t *visible, size_t matches)
{
    char source[64], totals[128];
    if (local_catalog_mode) snprintf(source, sizeof source, "Biblioteca do microSD");
    else snprintf(source, sizeof source, "Fonte HTTPS %zu de 4", server + 1);
    text(s, 42, 115, 450, LABEL, bright, source);
    snprintf(totals, sizeof totals, "%zu %s", matches, matches == 1 ? "jogo" : "jogos");
    right_text(s, 1238, 120, 260, BODY, gold, totals);
    if (*filter) {
        snprintf(totals, sizeof totals, "Busca · %s", filter);
        text(s, 500, 120, 440, SMALL, quiet, totals);
    }
    if (matches || queue_count) {
        char queue[132];
        if (queue_count)
            snprintf(queue, sizeof queue, "L Marcar  ·  ZR Iniciar fila (%zu)  ·  %s", queue_count,
                     install_storage == INST_STORAGE_SD ? "microSD" : "emuNAND/NAND");
        else snprintf(queue, sizeof queue, "L Marcar jogo para a fila");
        text(s, 42, 142, 1196, SMALL, soft_gold, queue);
    }
    box(s, 42, 162, 1196, 433, edge, shelf);
    if (!matches) {
        const char *title = *filter ? "Nenhum jogo encontrado" : "Sua biblioteca";
        const char *hint = *filter ? "Altere o termo da busca." :
                           local_catalog_mode || *sources[server] ? "Carregue a fonte selecionada para ver os jogos." :
                           "Configure o endereço HTTPS do catálogo para carregar a biblioteca.";
        text(s, 76, 212, 1120, SUBTITLE, bright, title);
        paragraph(s, 76, 276, 1120, BODY, quiet, hint, 2);
        return;
    }
    text(s, 76, 177, 224, SMALL, quiet, "Jogo");
    if (matches > ROWS) {
        char page[80];
        snprintf(page, sizeof page, "Página %zu de %zu", selected / ROWS + 1,
                 (matches - 1) / ROWS + 1);
        int end = 323 + measure(SMALL, page) + 12;
        for (int i = 0; i < 6; ++i) {
            fill(s, 302 + i, 189 - i, 1, 1 + i * 2, gold);
            fill(s, end + 5 - i, 189 - i, 1, 1 + i * 2, gold);
        }
        text(s, 323, 177, 450, SMALL, soft_gold, page);
    }
    text(s, 805, 177, 170, SMALL, quiet, "Formato");
    text(s, 945, 177, 120, SMALL, quiet, "Update");
    right_text(s, 1204, 177, 132, SMALL, quiet, "Base");
    size_t first = selected / ROWS * ROWS;
    for (size_t i = first; i < matches && i < first + ROWS; ++i) {
        const Item *item = &items[visible[i]];
        int y = 211 + (int)(i - first) * 45;
        bool focus = i == selected;
        box(s, 56, y, 1168, 40, focus ? gold : shelf, focus ? gold_tint : tile);
        if (focus) fill(s, 61, y + 8, 3, 24, gold);
        if (item->queue_order) {
            box(s, 74, y + 9, 22, 22, gold, gold);
            fill(s, 79, y + 19, 7, 3, canvas);
            fill(s, 84, y + 16, 7, 3, canvas);
        }
        text(s, item->queue_order ? 105 : 76, y + 6, item->queue_order ? 676 : 705,
             BODY, focus ? gold : bright, game_name(item));
        const char *ext = strrchr(item->file, '.');
        if (ext) text(s, 805, y + 8, 118, SMALL, bright, ext + 1);
        if (item->update_index < count) text(s, 945, y + 8, 125, SMALL, gold, "Disponível");
        char size[48];
        human_size(size, sizeof size, (double)item->size, false);
        right_text(s, 1204, y + 8, 132, SMALL, bright, size);
    }
}

static void draw_hud(size_t server, size_t selected, const size_t *visible, size_t matches,
                     bool confirm, bool ready)
{
    Surface s = begin_hud(confirm ? "Instalação" : "Catálogo");
    int x = 42;
    if (confirm && matches) {
        const Item *item = &items[visible[selected]];
        draw_details(s, item, ready);
        key_hint(s, &x, "A", ready ? "Instalar" : "Baixar seleção", true);
        if (!ready)
            key_hint(s, &x, "X", "Marcar / desmarcar", false);
        key_hint(s, &x, "ZR", "Trocar destino", false);
        key_hint(s, &x, "B", "Voltar", false);
    } else {
        draw_catalog(s, server, selected, visible, matches);
        if (matches) key_hint(s, &x, "A", "Abrir jogo", true);
        key_hint(s, &x, "Y", "Carregar", !matches && (local_catalog_mode || sources[server][0]));
        if (!local_catalog_mode) key_hint(s, &x, "X", "Editar URL", !matches && !sources[server][0]);
        key_hint(s, &x, "R", "Fonte", false);
        if (matches || *filter) key_hint(s, &x, "-", "Buscar", false);
        key_hint(s, &x, "ZL", "Instalados", false);
    }
    x = 1122;
    key_hint(s, &x, "+", "Sair", false);
    if (*status) {
        box(s, 42, 603, 1196, 36, edge, tile);
        text(s, 58, 609, 1164, SMALL, soft_gold, status);
    }
    framebufferEnd(&display);
}
