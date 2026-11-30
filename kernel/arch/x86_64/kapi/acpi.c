/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: acpi.c
 *    Description: Analisador ACPI de 64-bits escalável. Descobre e mapeia as tabelas
 *                 XSDT, FADT, MADT, DSDT e SSDT.
 *
 *         Author: Nelson Cole
 *   Created Date: 31/08/2026
 *
 *    Modified By: Nelson Cole
 *  Modified Date: 30/11/2026
 * ============================================================================
 */

#include <kernel/arch/x86_64/kapi/acpi.h>
#include <kernel/arch/x86_64/kapi/acpi_aml.h>
#include <kernel/kernel/mm/memory_map.h>
#include <kernel/arch/x86_64/mm/vmm.h>
#include <kernel/kernel/core/panic.h>
#include <kernel/lib/stdio.h>
#include <kernel/lib/string.h>

static acpi_sdt_header_t *g_xsdt = 0;
static acpi_sdt_header_t *g_dsdt = 0;

static acpi_sdt_header_t *g_ssdt[ACPI_MAX_TABLES];
static unsigned int g_ssdt_count = 0;

unsigned int g_acpi_pm_timer_port = 0;

static int acpi_validate_checksum(void *addr, unsigned int length)
{
    if (!addr || !length)
        return 0;

    uint8_t *bytes = (uint8_t *)addr;
    uint8_t sum = 0;

    for (unsigned int i = 0; i < length; i++)
        sum += bytes[i];

    return sum == 0;
}

static acpi_sdt_header_t *acpi_map_table(uint64_t physical_address)
{
    if (!physical_address)
        return 0;

    acpi_sdt_header_t *header =
        (acpi_sdt_header_t *)vmm_map_device(
            physical_address,
            sizeof(acpi_sdt_header_t));

    if (!header)
        return 0;

    if (header->length < sizeof(acpi_sdt_header_t))
        return 0;

    acpi_sdt_header_t *table =
        (acpi_sdt_header_t *)vmm_map_device(
            physical_address,
            header->length);

    if (!table)
        return 0;

    if (!acpi_validate_checksum(table, table->length))
        return 0;

    return table;
}

void *acpi_find_table(const char *signature)
{
    if (!g_xsdt || !signature)
        return 0;

    if (g_xsdt->length < sizeof(acpi_sdt_header_t))
        return 0;

    unsigned int entries =
        (g_xsdt->length - sizeof(acpi_sdt_header_t)) /
        sizeof(uint64_t);

    uint64_t *table_pointers =
        (uint64_t *)((uintptr_t)g_xsdt +
                     sizeof(acpi_sdt_header_t));

    for (unsigned int i = 0; i < entries; i++)
    {
        uint64_t physical_address = table_pointers[i];

        if (!physical_address)
            continue;

        acpi_sdt_header_t *candidate =
            (acpi_sdt_header_t *)vmm_map_device(
                physical_address,
                sizeof(acpi_sdt_header_t));

        if (!candidate)
            continue;

        if (memcmp(candidate->signature, signature, 4) != 0)
            continue;

        acpi_sdt_header_t *table =
            acpi_map_table(physical_address);

        if (!table)
        {
            kprintf("[ACPI ERRO] Tabela %.4s invalida.\n",
                    signature);
            continue;
        }

        kprintf("[ACPI] Tabela %.4s mapeada: 0x%lX (%u bytes)\n",
                signature,
                (unsigned long)table,
                table->length);

        return table;
    }

    kprintf("[ACPI AVISO] Tabela %.4s nao encontrada.\n",
            signature);

    return 0;
}

void *acpi_get_dsdt(void)
{
    uint8_t *fadt = (uint8_t *)acpi_find_table(ACPI_SIG_FADT);

    if (!fadt)
        return 0;

    uint32_t fadt_length = *(uint32_t *)(fadt + 4);

    if (fadt_length < 44)
        return 0;

    uint32_t dsdt32 = *(uint32_t *)(fadt + 40);
    uint64_t dsdt64 = 0;

    if (fadt_length >= 148)
        dsdt64 = *(uint64_t *)(fadt + 140);

    uint64_t dsdt_phys = dsdt64 ? dsdt64 : dsdt32;

    if (!dsdt_phys)
        return 0;

    acpi_sdt_header_t *dsdt = acpi_map_table(dsdt_phys);

    if (!dsdt)
    {
        kprintf("[ACPI ERRO] DSDT invalida.\n");
        return 0;
    }

    if (memcmp(dsdt->signature, ACPI_SIG_DSDT, 4) != 0)
        return 0;

    kprintf("[ACPI] DSDT localizada: 0x%lX (%u bytes)\n",
            (unsigned long)dsdt_phys,
            dsdt->length);

    return dsdt;
}

static void acpi_discover_ssdt(void)
{
    g_ssdt_count = 0;

    if (!g_xsdt)
        return;

    unsigned int entries =
        (g_xsdt->length - sizeof(acpi_sdt_header_t)) /
        sizeof(uint64_t);

    uint64_t *table_pointers =
        (uint64_t *)((uintptr_t)g_xsdt +
                     sizeof(acpi_sdt_header_t));

    for (unsigned int i = 0; i < entries; i++)
    {
        uint64_t physical_address = table_pointers[i];

        if (!physical_address)
            continue;

        acpi_sdt_header_t *header =
            (acpi_sdt_header_t *)vmm_map_device(
                physical_address,
                sizeof(acpi_sdt_header_t));

        if (!header)
            continue;

        if (memcmp(header->signature, ACPI_SIG_SSDT, 4) != 0)
            continue;

        acpi_sdt_header_t *table =
            acpi_map_table(physical_address);

        if (!table)
        {
            kprintf("[ACPI ERRO] SSDT invalida no indice %u.\n", i);
            continue;
        }

        if (g_ssdt_count >= ACPI_MAX_TABLES)
        {
            kprintf("[ACPI AVISO] Limite de SSDTs atingido.\n");
            break;
        }

        g_ssdt[g_ssdt_count++] = table;

        kprintf("[ACPI] SSDT %u localizada: 0x%lX (%u bytes)\n",
                g_ssdt_count,
                (unsigned long)table,
                table->length);
    }
}

static void acpi_read_pm_timer(void)
{
    uint8_t *fadt = (uint8_t *)acpi_find_table(ACPI_SIG_FADT);

    if (!fadt)
    {
        kprintf("[ACPI ERRO] FADT nao encontrada.\n");
        g_acpi_pm_timer_port = 0x408;
        return;
    }

    uint32_t fadt_length = *(uint32_t *)(fadt + 4);

    if (fadt_length >= 80)
        g_acpi_pm_timer_port = *(uint32_t *)(fadt + 76);

    if (g_acpi_pm_timer_port == 0)
        g_acpi_pm_timer_port = 0x408;

    kprintf("[ACPI] PM Timer: porta 0x%X\n",
            g_acpi_pm_timer_port);
}

unsigned int acpi_get_ioapic_irq(unsigned int isa_irq)
{
    acpi_madt_t *madt =
        (acpi_madt_t *)acpi_find_table(ACPI_SIG_MADT);

    if (!madt)
        return isa_irq;

    uintptr_t entry_ptr = (uintptr_t)madt + sizeof(acpi_madt_t);
    uintptr_t end_ptr =
        (uintptr_t)madt + madt->header.length;

    while (entry_ptr + sizeof(madt_entry_header_t) <= end_ptr)
    {
        madt_entry_header_t *entry =
            (madt_entry_header_t *)entry_ptr;

        if (entry->length < sizeof(madt_entry_header_t))
            break;

        if (entry_ptr + entry->length > end_ptr)
            break;

        if (entry->type == 2 &&
            entry->length >= sizeof(madt_int_override_t))
        {
            madt_int_override_t *override =
                (madt_int_override_t *)entry_ptr;

            if (override->bus_source == 0 &&
                override->irq_source == isa_irq)
            {
                kprintf("[ACPI] ISA IRQ %u -> GSI %u\n",
                        isa_irq,
                        override->gsi_target);

                return override->gsi_target;
            }
        }

        entry_ptr += entry->length;
    }

    return isa_irq;
}

static void acpi_load_aml_tables(void)
{
    kprintf("[ACPI] Inicializando subsistema AML...\n");

    if (acpi_aml_init() != 0)
    {
        kprintf("[ACPI ERRO] Falha ao inicializar AML.\n");
        return;
    }

    if (acpi_aml_parse_table(g_dsdt) != 0)
    {
        kprintf("[ACPI ERRO] Falha ao processar DSDT.\n");
        return;
    }

    for (unsigned int i = 0; i < g_ssdt_count; i++)
    {
        if (acpi_aml_parse_table(g_ssdt[i]) != 0)
        {
            kprintf("[ACPI ERRO] Falha ao processar SSDT %u.\n", i);
            continue;
        }
    }

    kprintf("[ACPI] Processamento AML concluido.\n");
}

void acpi_init(BOOT_INFO *boot_info)
{
    kprintf("[ACPI] Inicializando subsistema ACPI...\n");

    if (!boot_info || !boot_info->RsdpAddress)
    {
        kernel_panic("[ACPI ERRO] Endereco RSDP nao fornecido pelo UEFI!\n");
        for (;;);
    }

    acpi_rsdp_t *rsdp =
        (acpi_rsdp_t *)vmm_map_device(
            boot_info->RsdpAddress,
            sizeof(acpi_rsdp_t));

    if (!rsdp)
    {
        kernel_panic("[ACPI ERRO] Nao foi possivel mapear RSDP!\n");
        for (;;);
    }

    if (memcmp(rsdp->signature, "RSD PTR ", 8) != 0)
    {
        kernel_panic("[ACPI ERRO] Assinatura RSDP invalida!\n");
        for (;;);
    }

    if (rsdp->revision < 2 || !rsdp->xsdt_address)
    {
        kernel_panic("[ACPI ERRO] XSDT de 64-bits indisponivel!\n");
        for (;;);
    }

    if (rsdp->length < sizeof(acpi_rsdp_t))
    {
        kernel_panic("[ACPI ERRO] Tamanho RSDP invalido!\n");
        for (;;);
    }

    uint8_t rsdp_sum = 0;

    for (unsigned int i = 0; i < 20; i++)
        rsdp_sum += ((uint8_t *)rsdp)[i];

    if (rsdp_sum != 0)
    {
        kernel_panic("[ACPI ERRO] Checksum RSDP invalido!\n");
        for (;;);
    }

    uint8_t extended_sum = 0;

    for (unsigned int i = 0; i < rsdp->length; i++)
        extended_sum += ((uint8_t *)rsdp)[i];

    if (extended_sum != 0)
    {
        kernel_panic("[ACPI ERRO] Checksum estendido RSDP invalido!\n");
        for (;;);
    }

    kprintf("[ACPI] RSDP v%u validado (OEM: %.6s).\n",
            rsdp->revision,
            rsdp->oem_id);

    acpi_sdt_header_t *xsdt_header =
        (acpi_sdt_header_t *)vmm_map_device(
            rsdp->xsdt_address,
            sizeof(acpi_sdt_header_t));

    if (!xsdt_header)
    {
        kernel_panic("[ACPI ERRO] Nao foi possivel mapear XSDT!\n");
        for (;;);
    }

    g_xsdt = acpi_map_table(rsdp->xsdt_address);

    if (!g_xsdt ||
        memcmp(g_xsdt->signature, "XSDT", 4) != 0)
    {
        kernel_panic("[ACPI ERRO] XSDT invalida!\n");
        for (;;);
    }

    kprintf("[ACPI] XSDT montada: 0x%lX (%u bytes).\n",
            (unsigned long)g_xsdt,
            g_xsdt->length);

    acpi_read_pm_timer();

    g_dsdt = (acpi_sdt_header_t *)acpi_get_dsdt();

    if (!g_dsdt)
    {
        kernel_panic("[ACPI ERRO] DSDT nao encontrada!\n");
        for (;;);
    }

    acpi_discover_ssdt();

    kprintf("[ACPI] DSDT e %u SSDT(s) descobertas.\n",
            g_ssdt_count);

    acpi_load_aml_tables();

    kprintf("[ACPI] Inicializacao concluida.\n");
}

unsigned int acpi_pm_read(void)
{
    unsigned int value;

    unsigned short port =
        (g_acpi_pm_timer_port != 0)
        ? (unsigned short)g_acpi_pm_timer_port
        : 0x408;

    __asm__ __volatile__(
        "inl %%dx, %0"
        : "=a"(value)
        : "d"(port)
    );

    return value;
}

