#include "ncz.h"

#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <zstd.h>

enum { NCA_HEADER = 0x4000, SECTION_LIMIT = 262144, INPUT_SIZE = 64 * 1024, MAX_BLOCK_EXP = 24 };

typedef struct {
    uint64_t end, type;
    uint8_t key[16], counter[16];
} Section;

struct NczReader {
    FILE *file;
    Section *sections;
    unsigned section, section_count;
    uint64_t remaining, position, total;
    ZSTD_DCtx *zstd;
    ZSTD_inBuffer input;
    uint8_t *compressed;
    uint8_t header[NCA_HEADER];
    uint32_t *sizes, blocks, block_index;
    size_t block_size, block_offset, block_length;
    uint8_t *block;
    bool finished;
    Aes128CtrContext cipher;
};

static uint64_t le(const uint8_t *bytes, unsigned count)
{
    uint64_t result = 0;
    while (count) result = result * 256 + bytes[--count];
    return result;
}

static bool read_raw(NczReader *r, void *out, size_t size)
{
    if (size > r->remaining || fread(out, 1, size, r->file) != size) return false;
    r->remaining -= size;
    return true;
}

static bool read_sections(NczReader *r)
{
    uint8_t raw[64];
    if (!read_raw(r, r->header, sizeof r->header) || !read_raw(r, raw, 16) ||
        memcmp(raw, "NCZSECTN", 8)) return false;
    uint64_t count = le(raw + 8, 8);
    if (!count || count > SECTION_LIMIT || r->remaining < 8 ||
        count > (r->remaining - 8) / sizeof raw) return false;
    r->sections = calloc((size_t)count + 1, sizeof *r->sections);
    if (!r->sections) return false;
    uint64_t end = NCA_HEADER;
    for (uint64_t i = 0; i < count; ++i) {
        if (!read_raw(r, raw, sizeof raw)) return false;
        uint64_t start = le(raw, 8), size = le(raw + 8, 8), type = le(raw + 16, 8);
        if (!size || start > INT64_MAX || size > INT64_MAX - start ||
            (type != 1 && type != 3 && type != 4) || (type != 1 && start % 16))
            return false;
        if (!i && start > end) r->sections[r->section_count++] = (Section){ .end = start, .type = 1 };
        if (i && start != end) return false;
        end = start + size;
        if (end < NCA_HEADER) return false;
        if (end == NCA_HEADER) continue;
        Section *s = &r->sections[r->section_count++];
        s->end = end;
        s->type = type;
        memcpy(s->key, raw + 32, 16);
        memcpy(s->counter, raw + 48, 16);
    }
    r->total = end;
    return r->section_count != 0;
}

static bool read_block_table(NczReader *r)
{
    uint8_t hdr[16];
    if (!read_raw(r, hdr, sizeof hdr) || hdr[0] != 2 || hdr[1] != 1 || hdr[3] < 14 ||
        hdr[3] > MAX_BLOCK_EXP || le(hdr + 8, 8) != r->total - NCA_HEADER)
        return false;
    r->block_size = (size_t)1 << hdr[3];
    r->blocks = (uint32_t)le(hdr + 4, 4);
    if (r->blocks != (r->total - NCA_HEADER + r->block_size - 1) / r->block_size ||
        !r->blocks || r->blocks > r->remaining / 4 || r->blocks > 1048576)
        return false;
    r->sizes = malloc((size_t)r->blocks * sizeof(*r->sizes));
    r->block = malloc(r->block_size);
    r->compressed = malloc(r->block_size);
    uint64_t left = r->total - NCA_HEADER, payload = 0;
    if (!r->sizes || !r->block || !r->compressed) return false;
    for (uint32_t i = 0; i < r->blocks; ++i) {
        uint8_t raw[4];
        if (!read_raw(r, raw, sizeof raw)) return false;
        uint64_t expected = left < r->block_size ? left : r->block_size;
        uint32_t size = (uint32_t)le(raw, 4);
        if (!size || size > expected) return false;
        r->sizes[i] = size;
        payload += size;
        left -= expected;
    }
    return payload == r->remaining;
}

NczReader *ncz_open(FILE *file, uint64_t offset, uint64_t size, uint64_t *nca_size)
{
    NczReader *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->file = file;
    r->remaining = size;
    uint8_t magic[8];
    if (offset > INT64_MAX || fseeko(file, (off_t)offset, SEEK_SET) || !read_sections(r) ||
        !read_raw(r, magic, sizeof magic)) goto error;
    r->zstd = ZSTD_createDCtx();
    if (!r->zstd || ZSTD_isError(ZSTD_DCtx_setParameter(r->zstd, ZSTD_d_windowLogMax, 27))) goto error;
    if (!memcmp(magic, "NCZBLOCK", sizeof magic)) {
        if (!read_block_table(r)) goto error;
    } else {
        r->compressed = malloc(INPUT_SIZE);
        if (!r->compressed) goto error;
        memcpy(r->compressed, magic, sizeof magic);
        r->input = (ZSTD_inBuffer){ r->compressed, sizeof magic, 0 };
    }
    *nca_size = r->total;
    return r;
error:
    ncz_close(r);
    return NULL;
}

static bool fill_block(NczReader *r)
{
    uint32_t index = r->block_index;
    if (index >= r->blocks) return false;
    uint64_t left = r->total - NCA_HEADER - (uint64_t)index * r->block_size;
    size_t length = left < r->block_size ? (size_t)left : r->block_size;
    size_t stored = r->sizes[index];
    if (stored == length) {
        if (!read_raw(r, r->block, length)) return false;
    } else {
        if (!read_raw(r, r->compressed, stored) ||
            ZSTD_decompressDCtx(r->zstd, r->block, length, r->compressed, stored) != length) return false;
    }
    ++r->block_index;
    r->block_length = length;
    r->block_offset = 0;
    return true;
}

static bool expand(NczReader *r, uint8_t *out, size_t size)
{
    if (r->blocks) {
        while (size) {
            if (r->block_offset == r->block_length && !fill_block(r)) return false;
            size_t take = r->block_length - r->block_offset;
            if (take > size) take = size;
            memcpy(out, r->block + r->block_offset, take);
            r->block_offset += take;
            out += take;
            size -= take;
        }
        return true;
    }
    ZSTD_outBuffer output = { out, size, 0 };
    while (output.pos < size && !r->finished) {
        if (r->input.pos == r->input.size && r->remaining) {
            size_t take = r->remaining < INPUT_SIZE ? (size_t)r->remaining : INPUT_SIZE;
            if (!read_raw(r, r->compressed, take)) return false;
            r->input = (ZSTD_inBuffer){ r->compressed, take, 0 };
        }
        size_t previous_in = r->input.pos, previous_out = output.pos;
        size_t status = ZSTD_decompressStream(r->zstd, &output, &r->input);
        if (ZSTD_isError(status)) return false;
        if (status == 0) r->finished = true;
        if (!r->finished && previous_in == r->input.pos && previous_out == output.pos) return false;
    }
    return output.pos == size;
}

bool ncz_read(NczReader *r, void *buffer, size_t size)
{
    uint8_t *out = buffer;
    if (size > r->total - r->position) return false;
    while (size) {
        if (r->position < NCA_HEADER) {
            size_t take = NCA_HEADER - (size_t)r->position;
            if (take > size) take = size;
            memcpy(out, r->header + r->position, take);
            r->position += take;
            out += take;
            size -= take;
            continue;
        }
        Section *section = &r->sections[r->section];
        uint64_t left = section->end - r->position;
        size_t take = left < size ? (size_t)left : size;
        if (!expand(r, out, take)) return false;
        if (section->type == 3 || section->type == 4) {
            uint64_t start = r->section ? r->sections[r->section - 1].end : NCA_HEADER;
            if (r->position == start) {
                uint8_t ctr[16];
                memcpy(ctr, section->counter, 8);
                uint64_t block = start / 16;
                if (start % 16) return false;
                for (unsigned i = 0; i < 8; ++i) ctr[15 - i] = (uint8_t)(block >> (i * 8));
                aes128CtrContextCreate(&r->cipher, section->key, ctr);
            }
            aes128CtrCrypt(&r->cipher, out, out, take);
        }
        r->position += take;
        if (r->position == section->end) ++r->section;
        out += take;
        size -= take;
    }
    return true;
}

bool ncz_finish(NczReader *r)
{
    if (r->position != r->total) return false;
    if (r->blocks) return !r->remaining && r->block_index == r->blocks;
    if (!r->finished) {
        uint8_t extra;
        if (expand(r, &extra, 1)) return false;
    }
    return r->finished && !r->remaining && r->input.pos == r->input.size;
}

void ncz_close(NczReader *r)
{
    if (!r) return;
    ZSTD_freeDCtx(r->zstd);
    free(r->sections);
    free(r->sizes);
    free(r->block);
    free(r->compressed);
    free(r);
}
