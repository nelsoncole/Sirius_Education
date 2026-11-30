/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: acpi_aml.c
 *    Description: Parser estrutural AML para DSDT e SSDT.
 *
 *         Author: Nelson Cole
 *        License: MIT
 * ============================================================================
 */

#include <kernel/arch/x86_64/kapi/acpi.h>
#include <kernel/lib/stdio.h>
#include <kernel/lib/string.h>

#define AML_MAX_DEVICES       ACPI_MAX_DEVICES
#define AML_MAX_PATH          128
#define AML_MAX_HID           32
#define AML_MAX_CRS           1024

#define AML_ZERO_OP           0x00
#define AML_ONE_OP            0x01
#define AML_ONES_OP           0xFF
#define AML_BYTE_PREFIX       0x0A
#define AML_WORD_PREFIX       0x0B
#define AML_DWORD_PREFIX      0x0C
#define AML_STRING_PREFIX     0x0D
#define AML_QWORD_PREFIX      0x0E

#define AML_SCOPE_OP          0x10
#define AML_BUFFER_OP         0x11
#define AML_PACKAGE_OP        0x12
#define AML_METHOD_OP         0x14
#define AML_NAME_OP           0x08

#define AML_ROOT_PREFIX       0x5C
#define AML_PARENT_PREFIX     0x5E
#define AML_DUAL_NAME_PREFIX  0x2E
#define AML_MULTI_NAME_PREFIX 0x2F
#define AML_NULL_NAME         0x00

#define AML_EXT_OP_PREFIX     0x5B
#define AML_DEVICE_OP         0x82

typedef struct {
    char path[AML_MAX_PATH];
    char name[5];
    char hardware_id[AML_MAX_HID];

    uint8_t status;
    uint8_t has_status;
    uint8_t has_hid;

    uint8_t crs[AML_MAX_CRS];
    uint16_t crs_length;
    uint8_t has_crs;
} aml_device_t;

static aml_device_t g_aml_devices[AML_MAX_DEVICES];
static unsigned int g_aml_device_count = 0;

static char g_aml_scope[AML_MAX_PATH] = "\\";

static uint8_t *g_aml_table_start;
static uint8_t *g_aml_table_end;

static unsigned int aml_strlen(const char *str)
{
    unsigned int length = 0;

    if (!str)
        return 0;

    while (str[length])
        length++;

    return length;
}

static void aml_copy_string(char *dst, unsigned int size,
                            const char *src)
{
    if (!dst || !size)
        return;

    unsigned int i = 0;

    if (src) {
        while (i + 1 < size && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }

    dst[i] = 0;
}

static int aml_equal(const char *a, const char *b)
{
    if (!a || !b)
        return 0;

    while (*a && *b) {
        if (*a != *b)
            return 0;

        a++;
        b++;
    }

    return *a == *b;
}

static int aml_equal_n(const char *a, const char *b,
                       unsigned int length)
{
    for (unsigned int i = 0; i < length; i++) {
        if (a[i] != b[i])
            return 0;
    }

    return 1;
}

static uint32_t aml_read_u32(const uint8_t *ptr)
{
    return (uint32_t)ptr[0] |
           ((uint32_t)ptr[1] << 8) |
           ((uint32_t)ptr[2] << 16) |
           ((uint32_t)ptr[3] << 24);
}

static uint64_t aml_read_u64(const uint8_t *ptr)
{
    uint64_t value = 0;

    for (unsigned int i = 0; i < 8; i++)
        value |= (uint64_t)ptr[i] << (i * 8);

    return value;
}

static int aml_read_pkg_length(uint8_t **ptr,
                               uint8_t *end,
                               uint32_t *length)
{
    if (*ptr >= end)
        return -1;

    uint8_t lead = *(*ptr)++;
    unsigned int follow = lead >> 6;

    if ((unsigned int)(end - *ptr) < follow)
        return -1;

    if (follow == 0) {
        *length = lead & 0x3F;
        return 0;
    }

    uint32_t value = lead & 0x0F;

    for (unsigned int i = 0; i < follow; i++)
        value |= (uint32_t)*(*ptr)++ << (4 + i * 8);

    *length = value;

    return 0;
}

static int aml_read_integer(uint8_t **ptr,
                            uint8_t *end,
                            uint64_t *value)
{
    if (*ptr >= end)
        return -1;

    uint8_t opcode = *(*ptr)++;

    switch (opcode) {
        case AML_ZERO_OP:
            *value = 0;
            return 0;

        case AML_ONE_OP:
            *value = 1;
            return 0;

        case AML_ONES_OP:
            *value = 0xFFFFFFFFFFFFFFFFULL;
            return 0;

        case AML_BYTE_PREFIX:
            if (*ptr + 1 > end)
                return -1;

            *value = *(*ptr)++;
            return 0;

        case AML_WORD_PREFIX:
            if (*ptr + 2 > end)
                return -1;

            *value = (*ptr)[0] |
                     ((uint64_t)(*ptr)[1] << 8);

            *ptr += 2;
            return 0;

        case AML_DWORD_PREFIX:
            if (*ptr + 4 > end)
                return -1;

            *value = aml_read_u32(*ptr);
            *ptr += 4;
            return 0;

        case AML_QWORD_PREFIX:
            if (*ptr + 8 > end)
                return -1;

            *value = aml_read_u64(*ptr);
            *ptr += 8;
            return 0;

        default:
            return -1;
    }
}

static int aml_read_nameseg(uint8_t **ptr,
                            uint8_t *end,
                            char name[5])
{
    if (*ptr + 4 > end)
        return -1;

    for (unsigned int i = 0; i < 4; i++)
        name[i] = (char)*(*ptr)++;

    name[4] = 0;

    return 0;
}

static int aml_read_namestring(uint8_t **ptr,
                               uint8_t *end,
                               char *path,
                               unsigned int path_size)
{
    if (*ptr >= end || !path || path_size < 2)
        return -1;

    char result[AML_MAX_PATH];
    unsigned int position = 0;
    unsigned int segments = 0;

    result[0] = 0;

    if (**ptr == AML_ROOT_PREFIX) {
        (*ptr)++;
        result[position++] = '\\';
    } else {
        aml_copy_string(result, sizeof(result), g_aml_scope);
        position = aml_strlen(result);
    }

    while (*ptr < end && **ptr == AML_PARENT_PREFIX) {
        (*ptr)++;

        if (position > 1) {
            while (position > 1 &&
                   result[position - 1] != '.')
                position--;

            if (position > 1)
                position--;
        }
    }

    if (*ptr >= end)
        return -1;

    if (**ptr == AML_NULL_NAME) {
        (*ptr)++;

        aml_copy_string(path, path_size, result);
        return 0;
    }

    if (**ptr == AML_DUAL_NAME_PREFIX) {
        (*ptr)++;
        segments = 2;
    } else if (**ptr == AML_MULTI_NAME_PREFIX) {
        (*ptr)++;

        if (*ptr >= end)
            return -1;

        segments = *(*ptr)++;
    } else {
        segments = 1;
    }

    for (unsigned int i = 0; i < segments; i++) {
        char name[5];

        if (aml_read_nameseg(ptr, end, name) != 0)
            return -1;

        if (position > 1) {
            if (position + 1 >= sizeof(result))
                return -1;

            result[position++] = '.';
        }

        if (position + 4 >= sizeof(result))
            return -1;

        for (unsigned int j = 0; j < 4; j++)
            result[position++] = name[j];

        result[position] = 0;
    }

    aml_copy_string(path, path_size, result);

    return 0;
}

static aml_device_t *aml_find_device_path(const char *path)
{
    for (unsigned int i = 0; i < g_aml_device_count; i++) {
        if (aml_equal(g_aml_devices[i].path, path))
            return &g_aml_devices[i];
    }

    return 0;
}

static aml_device_t *aml_create_device(const char *path)
{
    if (g_aml_device_count >= AML_MAX_DEVICES)
        return 0;

    aml_device_t *device =
        &g_aml_devices[g_aml_device_count++];

    for (unsigned int i = 0; i < sizeof(*device); i++)
        ((uint8_t *)device)[i] = 0;

    aml_copy_string(device->path,
                    sizeof(device->path), path);

    unsigned int length = aml_strlen(path);

    if (length >= 4) {
        for (unsigned int i = 0; i < 4; i++)
            device->name[i] = path[length - 4 + i];

        device->name[4] = 0;
    }

    device->status = 0x0F;

    kprintf("[ACPI AML] Device: %s\n", device->path);

    return device;
}

static int aml_read_string(uint8_t **ptr,
                           uint8_t *end,
                           char *output,
                           unsigned int output_size)
{
    if (*ptr >= end || **ptr != AML_STRING_PREFIX)
        return -1;

    (*ptr)++;

    unsigned int i = 0;

    while (*ptr < end && **ptr != 0) {
        if (i + 1 < output_size)
            output[i++] = (char)**ptr;

        (*ptr)++;
    }

    if (*ptr >= end)
        return -1;

    (*ptr)++;

    output[i] = 0;

    return 0;
}

static int aml_read_buffer(uint8_t **ptr,
                           uint8_t *end,
                           uint8_t *output,
                           unsigned int output_size,
                           uint16_t *output_length)
{
    if (*ptr >= end || **ptr != AML_BUFFER_OP)
        return -1;

    (*ptr)++;

    uint32_t package_length;

    if (aml_read_pkg_length(ptr, end, &package_length) != 0)
        return -1;

    uint8_t *package_end = *ptr + package_length;

    if (package_end > end)
        return -1;

    uint64_t declared_size;

    if (aml_read_integer(ptr, package_end, &declared_size) != 0)
        return -1;

    unsigned int available = (unsigned int)(package_end - *ptr);

    unsigned int copy_length = available;

    if (copy_length > declared_size)
        copy_length = (unsigned int)declared_size;

    if (copy_length > output_size)
        copy_length = output_size;

    for (unsigned int i = 0; i < copy_length; i++)
        output[i] = (*ptr)[i];

    *output_length = (uint16_t)copy_length;

    *ptr = package_end;

    return 0;
}

static void aml_parse_name_object(uint8_t **ptr,
                                  uint8_t *end,
                                  aml_device_t *device)
{
    if (*ptr >= end || **ptr != AML_NAME_OP)
        return;

    (*ptr)++;

    char name[AML_MAX_PATH];

    if (aml_read_namestring(ptr, end,
                            name, sizeof(name)) != 0)
        return;

    if (*ptr >= end)
        return;

    if (aml_equal(name, "_HID") ||
        aml_equal(name, "_CID")) {

        char hardware_id[AML_MAX_HID];

        if (aml_read_string(ptr, end,
                            hardware_id,
                            sizeof(hardware_id)) == 0) {

            if (device && aml_equal(name, "_HID")) {
                aml_copy_string(device->hardware_id,
                                sizeof(device->hardware_id),
                                hardware_id);

                device->has_hid = 1;

                kprintf("[ACPI AML] HID %s = %s\n",
                        device->path,
                        device->hardware_id);
            }

            return;
        }

        uint64_t id;

        if (aml_read_integer(ptr, end, &id) == 0) {
            if (device && aml_equal(name, "_HID")) {
                device->hardware_id[0] = 0;

                device->has_hid = 1;

                kprintf("[ACPI AML] HID numerico encontrado: %s\n",
                        device->path);
            }

            return;
        }

        return;
    }

    if (aml_equal(name, "_STA")) {
        uint64_t status;

        if (aml_read_integer(ptr, end, &status) == 0) {
            if (device) {
                device->status = (uint8_t)status;
                device->has_status = 1;
            }
        }

        return;
    }

    if (aml_equal(name, "_CRS")) {
        if (!device)
            return;

        uint16_t length = 0;

        if (aml_read_buffer(ptr, end,
                            device->crs,
                            sizeof(device->crs),
                            &length) == 0) {

            device->crs_length = length;
            device->has_crs = 1;

            kprintf("[ACPI AML] CRS encontrado: %s (%u bytes)\n",
                    device->path, length);
        }

        return;
    }
}

static void aml_parse_terms(uint8_t **ptr,
                            uint8_t *end,
                            unsigned int depth,
                            aml_device_t *device);

static void aml_parse_scope(uint8_t **ptr,
                            uint8_t *end,
                            unsigned int depth,
                            aml_device_t *device)
{
    (*ptr)++;

    uint32_t package_length;

    if (aml_read_pkg_length(ptr, end, &package_length) != 0)
        return;

    uint8_t *package_end = *ptr + package_length;

    if (package_end > end)
        return;

    char path[AML_MAX_PATH];

    if (aml_read_namestring(ptr, package_end,
                            path, sizeof(path)) != 0) {
        *ptr = package_end;
        return;
    }

    char old_scope[AML_MAX_PATH];

    aml_copy_string(old_scope, sizeof(old_scope), g_aml_scope);
    aml_copy_string(g_aml_scope, sizeof(g_aml_scope), path);

    aml_parse_terms(ptr, package_end, depth + 1, device);

    aml_copy_string(g_aml_scope, sizeof(g_aml_scope), old_scope);

    *ptr = package_end;
}

static void aml_parse_device(uint8_t **ptr,
                             uint8_t *end,
                             unsigned int depth)
{
    (*ptr)++;

    if (*ptr >= end)
        return;

    if (**ptr != AML_DEVICE_OP)
        return;

    (*ptr)++;

    uint32_t package_length;

    if (aml_read_pkg_length(ptr, end, &package_length) != 0)
        return;

    uint8_t *package_end = *ptr + package_length;

    if (package_end > end)
        return;

    char path[AML_MAX_PATH];

    if (aml_read_namestring(ptr, package_end,
                            path, sizeof(path)) != 0) {
        *ptr = package_end;
        return;
    }

    aml_device_t *device = aml_create_device(path);

    if (device)
        aml_parse_terms(ptr, package_end, depth + 1, device);

    *ptr = package_end;
}

static void aml_parse_terms(uint8_t **ptr,
                            uint8_t *end,
                            unsigned int depth,
                            aml_device_t *device)
{
    if (depth > 32)
        return;

    while (*ptr < end) {
        uint8_t opcode = **ptr;

        if (opcode == AML_NAME_OP) {
            aml_parse_name_object(ptr, end, device);
            continue;
        }

        if (opcode == AML_SCOPE_OP) {
            aml_parse_scope(ptr, end, depth, device);
            continue;
        }

        if (opcode == AML_EXT_OP_PREFIX) {
            if (*ptr + 1 >= end)
                return;

            if ((*ptr)[1] == AML_DEVICE_OP) {
                aml_parse_device(ptr, end, depth);
                continue;
            }

            (*ptr) += 2;
            continue;
        }

        if (opcode == AML_METHOD_OP) {
            (*ptr)++;

            uint32_t package_length;

            if (aml_read_pkg_length(ptr, end,
                                    &package_length) != 0)
                return;

            if (*ptr + package_length > end)
                return;

            *ptr += package_length;
            continue;
        }

        if (opcode == AML_BUFFER_OP ||
            opcode == AML_PACKAGE_OP) {

            (*ptr)++;

            uint32_t package_length;

            if (aml_read_pkg_length(ptr, end,
                                    &package_length) != 0)
                return;

            if (*ptr + package_length > end)
                return;

            *ptr += package_length;
            continue;
        }

        if (opcode == AML_STRING_PREFIX) {
            (*ptr)++;

            while (*ptr < end && **ptr != 0)
                (*ptr)++;

            if (*ptr < end)
                (*ptr)++;

            continue;
        }

        if (opcode == AML_ZERO_OP ||
            opcode == AML_ONE_OP ||
            opcode == AML_ONES_OP) {
            (*ptr)++;
            continue;
        }

        if (opcode == AML_BYTE_PREFIX) {
            (*ptr) += (*ptr + 1 <= end) ? 2 : 1;
            continue;
        }

        if (opcode == AML_WORD_PREFIX) {
            (*ptr) += (*ptr + 3 <= end) ? 3 : 1;
            continue;
        }

        if (opcode == AML_DWORD_PREFIX) {
            (*ptr) += (*ptr + 5 <= end) ? 5 : 1;
            continue;
        }

        if (opcode == AML_QWORD_PREFIX) {
            (*ptr) += (*ptr + 9 <= end) ? 9 : 1;
            continue;
        }

        (*ptr)++;
    }
}

int acpi_aml_parse_table(void *table)
{
    if (!table)
        return -1;

    acpi_sdt_header_t *header =
        (acpi_sdt_header_t *)table;

    if (header->length <= sizeof(acpi_sdt_header_t))
        return -1;

    if (!aml_equal_n((const char *)header->signature,
                     "DSDT", 4) &&
        !aml_equal_n((const char *)header->signature,
                     "SSDT", 4))
        return -1;

    g_aml_table_start =
        (uint8_t *)table + sizeof(acpi_sdt_header_t);

    g_aml_table_end =
        (uint8_t *)table + header->length;

    g_aml_scope[0] = '\\';
    g_aml_scope[1] = 0;

    kprintf("[ACPI AML] A analisar %.4s (%u bytes)...\n",
            header->signature,
            header->length);

    aml_parse_terms(&g_aml_table_start,
                    g_aml_table_end,
                    0,
                    0);

    kprintf("[ACPI AML] Dispositivos encontrados: %u\n",
            g_aml_device_count);

    return 0;
}

int acpi_aml_init(void)
{
    g_aml_device_count = 0;

    kprintf("[ACPI AML] Inicializando namespace AML...\n");

    return 0;
}

int acpi_get_device(const char *hardware_id,
                    acpi_device_t *device)
{
    if (!hardware_id || !device)
        return -1;

    for (unsigned int i = 0; i < g_aml_device_count; i++) {
        aml_device_t *source = &g_aml_devices[i];

        if (!source->has_hid)
            continue;

        if (!aml_equal(source->hardware_id, hardware_id))
            continue;

        for (unsigned int j = 0; j < sizeof(*device); j++)
            ((uint8_t *)device)[j] = 0;

        aml_copy_string(device->name,
                        sizeof(device->name),
                        source->name);

        aml_copy_string(device->hardware_id,
                        sizeof(device->hardware_id),
                        source->hardware_id);

        device->status = source->status;

        return 0;
    }

    return -1;
}

int acpi_get_i2c_resources(const char *hardware_id,
                           acpi_resource_i2c_t *resources,
                           unsigned int max_resources)
{
    (void)hardware_id;
    (void)resources;
    (void)max_resources;

    return -1;
}

int acpi_get_gpio_resources(const char *hardware_id,
                            acpi_resource_gpio_t *resources,
                            unsigned int max_resources)
{
    (void)hardware_id;
    (void)resources;
    (void)max_resources;

    return -1;
}
