#pragma once
#include <switch.h>

typedef struct {
    NcmContentMetaKey key;
    u64 storage_id;
} XfoilStorageRecord;

Result xfoilOpenInstallServices(void);
void xfoilCloseInstallServices(void);
Result xfoilPushRecord(u64 application_id, const XfoilStorageRecord *records, size_t count);
Result xfoilImportTicket(const void *ticket, size_t ticket_size, const void *cert, size_t cert_size);
