#include "module_transport_report.h"

#include <string.h>

size_t module_transport_package_read(const char *file, uint32_t offset,
                                     uint8_t *buffer, size_t capacity,
                                     uint32_t *total, void *context)
{
    const module_transport_package_assets_t *assets =
        (const module_transport_package_assets_t *)context;
    if (!assets || !file || !buffer || !total || !capacity) return 0;
    const uint8_t *begin = NULL;
    const uint8_t *end = NULL;
    if (strcmp(file, "package.json") == 0) {
        begin = assets->json_start;
        end = assets->json_end;
    } else if (strcmp(file, "package.tar.zst") == 0) {
        begin = assets->archive_start;
        end = assets->archive_end;
    } else {
        return 0;
    }
    if (!begin || !end || end <= begin) return 0;
    const size_t length = (size_t)(end - begin);
    if (!length || length > UINT32_MAX) return 0;
    *total = (uint32_t)length;
    if (offset >= length) return 0;
    size_t count = length - offset;
    if (count > capacity) count = capacity;
    memcpy(buffer, begin + offset, count);
    return count;
}
