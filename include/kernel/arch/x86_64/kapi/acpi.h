/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: acpi.h
 *    Description: Estruturas de controlo e protótipos para o ACPI Parser
 *                 (XSDT/MADT) sintonizado em ambiente de 64-bits.
 * 
 *         Author: Nelson Cole
 *   Created Date: 31/08/2026
 * 
 *    Modified By: Nelson Cole
 *  Modified Date: 30/11/2026
 * 
 *        License: MIT
 * ============================================================================
 */

#ifndef _ACPI_H_
#define _ACPI_H_

#include <kernel/boot_info.h>
#include <kernel/lib/stdint.h>
#include <kernel/lib/stddef.h>

#define ACPI_SIG_MADT   "APIC"
#define ACPI_SIG_FADT   "FACP"
#define ACPI_SIG_HPET   "HPET"
#define ACPI_SIG_MCFG   "MCFG"
#define ACPI_SIG_DSDT   "DSDT"
#define ACPI_SIG_SSDT   "SSDT"
#define ACPI_SIG_SBST   "SBST"
#define ACPI_SIG_WAET   "WAET"

#define ACPI_MAX_TABLES       128
#define ACPI_MAX_DEVICES      128
#define ACPI_MAX_RESOURCES    32

#define ACPI_RESOURCE_MEMORY  0x01
#define ACPI_RESOURCE_IO      0x02
#define ACPI_RESOURCE_IRQ     0x03
#define ACPI_RESOURCE_GPIO    0x04
#define ACPI_RESOURCE_I2C     0x05

#define ACPI_GPIO_INT_EDGE    0
#define ACPI_GPIO_INT_LEVEL   1

#define ACPI_GPIO_ACTIVE_HIGH 0
#define ACPI_GPIO_ACTIVE_LOW  1

typedef struct {
    unsigned char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    unsigned char oem_id[6];
    unsigned char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed)) acpi_sdt_header_t;

typedef struct {
    acpi_sdt_header_t header;
    uint32_t local_apic_address;
    uint32_t flags;
} __attribute__((packed)) acpi_madt_t;

typedef struct {
    uint8_t type;
    uint8_t length;
} __attribute__((packed)) madt_entry_header_t;

typedef struct {
    madt_entry_header_t header;
    uint8_t bus_source;
    uint8_t irq_source;
    uint32_t gsi_target;
    uint16_t flags;
} __attribute__((packed)) madt_int_override_t;

typedef struct {
    unsigned char signature[8];
    uint8_t checksum;
    unsigned char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed)) acpi_rsdp_t;

typedef struct {
    uint8_t type;
    uint8_t length;
} __attribute__((packed)) acpi_resource_header_t;

typedef struct {
    uint8_t type;
    uint64_t base_address;
    uint64_t length;
    uint32_t flags;
} acpi_resource_memory_t;

typedef struct {
    uint8_t type;
    uint16_t address;
    uint32_t speed;
    uint8_t address_mode;
} acpi_resource_i2c_t;

typedef struct {
    uint8_t type;
    uint32_t pin;
    uint8_t trigger;
    uint8_t polarity;
    uint8_t sharing;
} acpi_resource_gpio_t;

typedef struct {
    uint8_t type;
    uint32_t irq;
    uint8_t trigger;
    uint8_t polarity;
    uint8_t sharing;
} acpi_resource_irq_t;

typedef struct {
    uint8_t type;
    union {
        acpi_resource_memory_t memory;
        acpi_resource_i2c_t i2c;
        acpi_resource_gpio_t gpio;
        acpi_resource_irq_t irq;
    } data;
} acpi_resource_t;

typedef struct {
    char name[5];
    char hardware_id[16];
    char compatible_id[16];
    uint8_t status;
    uint8_t resource_count;
    acpi_resource_t resources[ACPI_MAX_RESOURCES];
} acpi_device_t;

void acpi_init(BOOT_INFO *boot_info);

void *acpi_find_table(const char *signature);
void *acpi_get_dsdt(void);

unsigned int acpi_get_ioapic_irq(unsigned int isa_irq);
unsigned int acpi_pm_read(void);

int acpi_aml_init(void);
int acpi_aml_parse_table(void *table);

int acpi_get_device(const char *hardware_id, acpi_device_t *device);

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