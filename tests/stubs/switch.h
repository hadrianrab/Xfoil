/* STUB apenas para checagem de sintaxe no PC. NÃO é a libnx. */
#ifndef STUB_SWITCH_H
#define STUB_SWITCH_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t s64; typedef int32_t s32;
typedef u32 Result;
#define R_FAILED(r) ((r) != 0)
#define R_SUCCEEDED(r) ((r) == 0)
#define FS_MAX_PATH 0x301
typedef enum { NcmStorageId_BuiltInUser = 4, NcmStorageId_SdCard = 5, NcmStorageId_GameCard = 2 } NcmStorageId;
typedef struct { u8 c[0x10]; } NcmContentId;
typedef struct { u8 uuid[0x10]; } NcmPlaceHolderId;
typedef struct { u64 id; u32 version; u8 type; u8 install_type; u8 padding[2]; } NcmContentMetaKey;
typedef struct { int dummy; } NcmContentStorage;
typedef struct { int dummy; } NcmContentMetaDatabase;
typedef struct { u8 meta_type, storageID, rights_check, reserved; u32 version; u64 application_id; } NsApplicationContentMetaStatus;
typedef struct { u8 key[16], counter[16]; size_t offset; } Aes128CtrContext;
void aes128CtrContextCreate(Aes128CtrContext *ctx, const void *key, const void *ctr);
void aes128CtrCrypt(Aes128CtrContext *ctx, void *dst, const void *src, size_t size);
typedef struct { int dummy; } FsFileSystem;
typedef struct { uint8_t opaque[256]; } Sha256Context;
typedef enum { FsFileSystemType_ContentMeta = 5 } FsFileSystemType;
typedef enum { FsContentAttributes_All = 0 } FsContentAttributes;
Result ncmInitialize(void); void ncmExit(void);
Result nsInitialize(void); void nsExit(void);

Result ncmOpenContentStorage(NcmContentStorage *cs, NcmStorageId id);
void ncmContentStorageClose(NcmContentStorage *cs);
Result ncmOpenContentMetaDatabase(NcmContentMetaDatabase *db, NcmStorageId id);
void ncmContentMetaDatabaseClose(NcmContentMetaDatabase *db);
Result ncmContentStorageGetFreeSpaceSize(NcmContentStorage *cs, s64 *out);
Result ncmContentStorageHas(NcmContentStorage *cs, bool *out, const NcmContentId *id);
Result ncmContentStorageGeneratePlaceHolderId(NcmContentStorage *cs, NcmPlaceHolderId *out);
Result ncmContentStorageDeletePlaceHolder(NcmContentStorage *cs, const NcmPlaceHolderId *id);
Result ncmContentStorageCreatePlaceHolder(NcmContentStorage *cs, const NcmContentId *c, const NcmPlaceHolderId *p, s64 size);
Result ncmContentStorageWritePlaceHolder(NcmContentStorage *cs, const NcmPlaceHolderId *p, u64 off, const void *d, size_t n);
Result ncmContentStorageRegister(NcmContentStorage *cs, const NcmContentId *c, const NcmPlaceHolderId *p);
Result ncmContentStorageDelete(NcmContentStorage *cs, const NcmContentId *c);
Result ncmContentStorageGetSizeFromContentId(NcmContentStorage *cs, s64 *out, const NcmContentId *id);
Result ncmContentStorageGetPath(NcmContentStorage *cs, char *out, size_t cap, const NcmContentId *c);
Result ncmContentMetaDatabaseSet(NcmContentMetaDatabase *db, const NcmContentMetaKey *k, const void *d, u64 n);
Result ncmContentMetaDatabaseRemove(NcmContentMetaDatabase *db, const NcmContentMetaKey *k);
Result ncmContentMetaDatabaseCommit(NcmContentMetaDatabase *db);
Result nsListApplicationContentMetaStatus(u64 app, s32 index, NsApplicationContentMetaStatus *out, s32 count, s32 *outc);
Result ncmContentMetaDatabaseHas(NcmContentMetaDatabase *db, bool *exists, const NcmContentMetaKey *key);

Result fsOpenFileSystemWithId(FsFileSystem *out, u64 id, FsFileSystemType t, const char *p, FsContentAttributes a);
void fsFsClose(FsFileSystem *fs);
int fsdevMountDevice(const char *name, FsFileSystem fs);
int fsdevUnmountDevice(const char *name);
void sha256ContextCreate(Sha256Context *c);
void sha256ContextUpdate(Sha256Context *c, const void *d, size_t n);
void sha256ContextGetHash(Sha256Context *c, void *out);
#endif
