/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: smp.h
 *    Description: Estruturas de controle da tabela MADT (Multiple APIC 
 *                 Description Table) e protótipos de inicialização SMP.
 * 
 *         Author: Nelson Cole
 *   Created Date: 31/08/2026
 * 
 *    Modified By: Nelson Cole
 *  Modified Date: 31/08/2026
 * 
 *        License: MIT
 * ============================================================================
 */

#ifndef _SMP_H_
#define _SMP_H_

#include <kernel/lib/stdint.h>
#include <kernel/arch/x86_64/kapi/acpi.h>
#include <kernel/boot_info.h>

/*
 * Sub-tabela Tipo 0: Processor Local APIC
 * Representa cada CPU/Thread física disponível no hardware.
 */
typedef struct {
    madt_entry_header_t header;
    uint8_t  acpi_processor_id;     // ID do Processador pelo ACPI
    uint8_t  apic_id;               // ID real do Local APIC (O alvo dos IPIs)
    uint32_t flags;                 // Bit 0 = Enabled, Bit 1 = Online Capable
} __attribute__((packed)) madt_lapic_entry_t;

/* Protótipos Globais */
void smp_init(BOOT_INFO *boot_info);

#endif // _SMP_H_
