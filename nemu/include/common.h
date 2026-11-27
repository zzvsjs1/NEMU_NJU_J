/***************************************************************************************
 * Copyright (c) 2014-2024 Zihao Yu, Nanjing University
 *
 * NEMU is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 *
 * See the Mulan PSL v2 for more details.
 ***************************************************************************************/

#ifndef __COMMON_H__
#define __COMMON_H__

#include <stdint.h>
#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include <generated/autoconf.h>
#include <macro.h>

#ifdef CONFIG_TARGET_AM
#include <klib.h>
#else
#include <assert.h>
#include <stdlib.h>
#endif

#if CONFIG_MBASE + CONFIG_MSIZE > 0x100000000ul
#define PMEM64 1
#endif

typedef MUXDEF(CONFIG_ISA64, uint64_t, uint32_t) word_t;
typedef MUXDEF(CONFIG_ISA64, int64_t, int32_t) sword_t;
#define FMT_WORD MUXDEF(CONFIG_ISA64, "0x%016" PRIx64, "0x%08" PRIx32)
#define FMT_DECIMAL_WORD MUXDEF(CONFIG_ISA64, "%" PRIu64, "%" PRIu32)
#define FMT_DECIMAL_WORD_SIGN MUXDEF(CONFIG_ISA64, "%" PRId64, "%" PRId32)
#define FMT_WORD_SCAN MUXDEF(CONFIG_ISA64, "%" SCNu64, "%" SCNu32)
#define FMT_WORD_PURE MUXDEF(CONFIG_ISA64, PRIu64, PRIu32)

typedef word_t rtlreg_t;
typedef word_t vaddr_t;
/* Addresses known to lie in RAM fit this width. Snapshots and DiffTest use it on the wire. */
typedef MUXDEF(PMEM64, uint64_t, uint32_t) pmem_addr_t;

/*
 * RV64 Bare addresses and Sv39 PPNs must reach RAM/MMIO decoding in full.
 * Narrowing to the size of the installed RAM would alias unmapped addresses.
 */
#if defined(CONFIG_RV64) || defined(PMEM64)
typedef uint64_t paddr_t;
#define FMT_PADDR MUXDEF(PMEM64, "0x%016", "0x%08") PRIx64
#else
typedef uint32_t paddr_t;
#define FMT_PADDR "0x%08" PRIx32
#endif

typedef uint16_t ioaddr_t;

#include <debug.h>

#endif
