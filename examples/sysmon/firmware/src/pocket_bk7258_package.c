/*
 * pocket_bk7258_package.c — Zero-copy pocket_package_source_v1 over an embedded
 * .pkb bundle linked in .rodata (flash XIP on BK7258 or static memory on host).
 */
#include "pocket_bk7258.h"

#include <string.h>

static int32_t pkg_length(void *context, size_t *out)
{
    const pocket_bk7258_package_t *pkg = (const pocket_bk7258_package_t *)context;
    if (pkg == NULL || out == NULL || (pkg->data == NULL && pkg->size != 0)) {
        return POCKET_STATUS_INVALID;
    }
    *out = pkg->size;
    return POCKET_STATUS_OK;
}

static int32_t pkg_bytes(void *context, const uint8_t **out, size_t *size)
{
    if (out == NULL || size == NULL) {
        return POCKET_STATUS_INVALID;
    }
    int32_t status = pkg_length(context, size);
    if (status != POCKET_STATUS_OK) {
        return status;
    }
    *out = ((const pocket_bk7258_package_t *)context)->data;
    return POCKET_STATUS_OK;
}

static int32_t pkg_read_range(void *context, size_t offset, uint8_t *out,
                              size_t capacity, size_t *size)
{
    const pocket_bk7258_package_t *pkg = (const pocket_bk7258_package_t *)context;
    if (pkg == NULL || size == NULL || offset > pkg->size ||
        (out == NULL && capacity != 0) || (pkg->data == NULL && pkg->size != 0)) {
        return POCKET_STATUS_INVALID;
    }
    size_t avail = pkg->size - offset;
    if (avail > capacity) {
        avail = capacity;
    }
    if (avail != 0) {
        memcpy(out, pkg->data + offset, avail);
    }
    *size = avail;
    return POCKET_STATUS_OK;
}

static int32_t pkg_take(void *context, pocket_package_storage *out)
{
    if (out == NULL) {
        return POCKET_STATUS_INVALID;
    }
    *out = (pocket_package_storage){.struct_size = sizeof(*out)};
    return pkg_bytes(context, &out->bytes, &out->length);
}

static const pocket_package_source_v1 s_pkg_vtable = {
    .struct_size = sizeof(s_pkg_vtable),
    .length = pkg_length,
    .all = pkg_bytes,
    .range = pkg_read_range,
    .take = pkg_take,
    .sections = NULL,
};

const pocket_package_source_v1 *pocket_bk7258_package_vtable(void)
{
    return &s_pkg_vtable;
}
