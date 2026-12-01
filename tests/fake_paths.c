/* Redireciona "xfcnmt:/" para um diretório temporário (somente nos testes). */
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#define FAKE_DIR "/tmp/xfoil-fakecnmt"
FILE *t_fopen(const char *path, const char *mode)
{
    char mapped[256];
    if (!strncmp(path, "xfcnmt:/", 8)) {
        snprintf(mapped, sizeof mapped, FAKE_DIR "/%s", path + 8);
        return fopen(mapped, mode);
    }
    return fopen(path, mode);
}
DIR *t_opendir(const char *path)
{
    return opendir(!strncmp(path, "xfcnmt:/", 8) ? FAKE_DIR : path);
}
