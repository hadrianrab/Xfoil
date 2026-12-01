#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct NczReader NczReader;
NczReader *ncz_open(FILE *file, uint64_t offset, uint64_t size, uint64_t *nca_size);
bool ncz_read(NczReader *reader, void *out, size_t size);
bool ncz_finish(NczReader *reader);
void ncz_close(NczReader *reader);
