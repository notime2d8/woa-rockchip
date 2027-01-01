/* SPDX-License-Identifier: BSD-3-Clause
 * What rk3588_perf.c needs of TF-A, for perf_test.c. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define CRU_BASE 0xfd7c0000u
#define CRU_CLKSEL_CON(i) ((i) * 0x4 + 0x300)
#define GPUGRF_BASE 0xfd5a0000u
#define NPUGRF_BASE 0xfd5a2000u
#define BIT_32(n) (1u << (n))
#define BIT(n) (1ul << (n))
#define WMSK_BIT(n) (1u << ((n) + 16))
#define BITS_WITH_WMASK(b, m, s) (((uint32_t)(b) << (s)) | ((uint32_t)(m) << ((s) + 16)))
#define BIT_WITH_WMSK(n) ((1u << (n)) | (1u << ((n) + 16)))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(a[0]))
#define MASTER 0u
#define BUCK 0u
#define REGULATOR_ID_MASK 0xfu
enum { RK_SIP_E_SUCCESS = 0, RK_SIP_E_NOT_SUPPORTED = -1, RK_SIP_E_INVALID_PARAM = -2 };
typedef int spinlock_t;
#define spin_lock(l) ((void)(l))
#define spin_unlock(l) ((void)(l))
uint32_t mmio_read_32(uintptr_t a); void mmio_write_32(uintptr_t a, uint32_t v); void udelay(uint32_t us);
int rk3588_board_rk806_set_voltage(uint32_t id, uint32_t uv);
int rk3588_perf_enable(uint32_t, uint32_t, uint32_t, uint32_t);
int rk3588_perf_set(uint32_t, uint32_t); int rk3588_perf_get(uint32_t, uint32_t *, uint32_t *, uint32_t *);
