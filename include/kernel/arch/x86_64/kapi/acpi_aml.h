/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: acpi_aml.h
 *    Description: Estruturas e protótipos do parser AML do subsistema ACPI.
 *
 *         Author: Nelson Cole
 *        License: MIT
 * ============================================================================
 */

#ifndef _ACPI_AML_H_
#define _ACPI_AML_H_

#include <kernel/lib/stdint.h>
#include <kernel/lib/stddef.h>
#include <kernel/arch/x86_64/kapi/acpi.h>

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

int acpi_aml_init(void);

int acpi_aml_parse_table(void *table);

int acpi_get_device(
    const char *hardware_id,
    acpi_device_t *device
);

int acpi_get_i2c_resources(
    const char *hardware_id,
    acpi_resource_i2c_t *resources,
    unsigned int max_resources
);

int acpi_get_gpio_resources(
    const char *hardware_id,
    acpi_resource_gpio_t *resources,
    unsigned int max_resources
);

#endif
