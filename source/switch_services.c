#include "switch_services.h"

/* IPC layouts referenced from Awoo Installer's ns_ext and es implementations. */
static Service manager, entitlement;

Result xfoilOpenInstallServices(void)
{
    Result rc = nsGetApplicationManagerInterface(&manager);
    if (R_FAILED(rc)) return rc;
    rc = smGetService(&entitlement, "es");
    if (R_FAILED(rc)) serviceClose(&manager);
    return rc;
}

void xfoilCloseInstallServices(void)
{
    serviceClose(&entitlement);
    serviceClose(&manager);
}

Result xfoilPushRecord(u64 application_id, const XfoilStorageRecord *records, size_t count)
{
    _Static_assert(sizeof(XfoilStorageRecord) == 24, "NS storage record ABI");
    struct {
        u8 event;
        u8 padding[7];
        u64 id;
    } request = { .event = 3, .id = application_id };
    return serviceDispatchIn(&manager, 16, request,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
        .buffers = { { records, count * sizeof(*records) } });
}

Result xfoilImportTicket(const void *ticket, size_t ticket_size, const void *cert, size_t cert_size)
{
    return serviceDispatch(&entitlement, 1,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                          SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
        .buffers = { { ticket, ticket_size }, { cert, cert_size } });
}
