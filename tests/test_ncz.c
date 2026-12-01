#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <openssl/evp.h>
#include <zstd.h>
#include "ncz.h"

enum { HEADER = 0x4000, BLOCK = 0x4000, TAIL = BLOCK + 77 };

static void write_le(FILE *file, uint64_t value, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        assert(fputc((int)(value & 255), file) != EOF);
        value >>= 8;
    }
}

static void run(bool block_mode, bool truncated, unsigned sections)
{
    uint8_t plain[TAIL], packed[TAIL + 200], expected[TAIL], reconstructed[HEADER + TAIL];
    memset(plain, 0x43, sizeof plain);
    uint8_t header[HEADER], key[16] = {1}, counter[16] = {2};
    memset(header, 0x12, sizeof header);
    FILE *file = tmpfile();
    assert(file && fwrite(header, 1, sizeof header, file) == sizeof header);
    assert(fwrite("NCZSECTN", 1, 8, file) == 8);
    write_le(file, sections, 8);
    for (unsigned i = 0; i < sections; ++i) {
        size_t offset = sections == 1 ? 0xC00 : HEADER + 16 * i;
        size_t size = i + 1 == sections ? HEADER + TAIL - offset : 16;
        write_le(file, offset, 8);
        write_le(file, size, 8);
        write_le(file, 3, 8);
        write_le(file, 0, 8);
        assert(fwrite(key, 1, 16, file) == 16 && fwrite(counter, 1, 16, file) == 16);
    }
    size_t length = ZSTD_compress(packed, sizeof packed, plain, block_mode ? BLOCK : TAIL, 3);
    assert(!ZSTD_isError(length));
    if (block_mode) {
        assert(fwrite("NCZBLOCK", 1, 8, file) == 8);
        write_le(file, 0x0E000102, 4);
        write_le(file, 2, 4);
        write_le(file, TAIL, 8);
        write_le(file, length, 4);
        write_le(file, TAIL - BLOCK, 4);
    }
    assert(fwrite(packed, 1, length, file) == length);
    if (block_mode) assert(fwrite(plain + BLOCK, 1, TAIL - BLOCK, file) == TAIL - BLOCK);
    off_t stored = ftello(file);
    uint64_t size;
    NczReader *reader = ncz_open(file, 0, (uint64_t)stored - truncated, &size);
    if (truncated && block_mode) {
        assert(!reader);
        fclose(file);
        return;
    }
    assert(reader && size == sizeof reconstructed);
    bool started = ncz_read(reader, reconstructed, HEADER + 7);
    bool success = started && ncz_read(reader, reconstructed + HEADER + 7, TAIL - 7) && ncz_finish(reader);
    assert(success == !truncated);
    if (success) {
        counter[14] = 4;
        EVP_CIPHER_CTX *cipher = EVP_CIPHER_CTX_new();
        int written;
        assert(cipher && EVP_EncryptInit_ex(cipher, EVP_aes_128_ctr(), NULL, key, counter));
        assert(EVP_EncryptUpdate(cipher, expected, &written, plain, TAIL) && written == TAIL);
        EVP_CIPHER_CTX_free(cipher);
        assert(!memcmp(header, reconstructed, HEADER));
        assert(!memcmp(expected, reconstructed + HEADER, TAIL));
    }
    ncz_close(reader);
    fclose(file);
}

int main(void)
{
    run(false, false, 1);
    run(false, false, 704);
    run(true, false, 1024);
    run(true, false, 1);
    run(false, true, 1);
    run(true, true, 1);
    puts("OK: NCZ sólido e em blocos, AES-CTR, 704/1024 seções e truncamento");
    return 0;
}
