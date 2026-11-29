/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: stdint.h
 *    Description: Definições de tipos fundamentais utilizadas pelo kernel.
 *
 *         Author: Nelson Cole
 *   Created Date: 28/08/2026
 *
 *    Modified By: Nelson Cole
 *  Modified Date: 29/08/2026
 *
 *        License: MIT
 * ============================================================================
 */

#ifndef _STDINT_H_
#define _STDINT_H_

typedef char int8_t;
typedef unsigned char uint8_t;

typedef short int16_t;
typedef unsigned short uint16_t;

typedef int int32_t;
typedef unsigned int uint32_t;

typedef long long int64_t;
typedef unsigned long long uint64_t;

typedef long int intptr_t;
typedef unsigned long long uintptr_t;

#define UINT64_MAX 18446744073709551615ULL

#endif
