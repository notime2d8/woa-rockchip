/* SPDX-License-Identifier: BSD-3-Clause
 * What rk3588_cppc.c needs of TF-A, for heat_test.c. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(a[0]))
#define MHZ 1000000UL
#define MASTER 0u
#define BUCK 0u
#define REGULATOR_ID_MASK 0xfu
enum { RK_SIP_E_SUCCESS = 0, RK_SIP_E_NOT_SUPPORTED = -1, RK_SIP_E_INVALID_PARAM = -2 };
enum { SCMI_CLK_CPUL, SCMI_CLK_CPUB01, SCMI_CLK_CPUB23 };
typedef int spinlock_t;
extern int locked;
void spin_lock(int *l); void spin_unlock(int *l);
extern uint8_t share[0x2000];		/* the diagnostics page, then the PCC page */
#define CPPC_DIAG_PAGE_BASE ((uintptr_t)share)
#define CPPC_PCC_PAGE_BASE ((uintptr_t)share + 0x1000)
#define BITS_WITH_WMASK(b, m, s) (((uint32_t)(b) << (s)) | ((uint32_t)(m) << ((s) + 16)))
#define BIGCORE0GRF_BASE 0xfd590000ul
#define BIGCORE1GRF_BASE 0xfd592000ul
#define LITCOREGRF_BASE 0xfd594000ul
#define DSUGRF_BASE 0xfd598000ul
#define NSTIMER0_BASE 0xfeae0000ul
#define MAILBOX0_BASE 0xfec60000ul
#define MAILBOX_B2A_INTEN 0x28
#define MAILBOX_B2A_STATUS 0x2c
#define MAILBOX_B2A_CMD(n) (0x30 + 8 * (n))
#define MAILBOX_B2A_DAT(n) (0x34 + 8 * (n))
uint32_t mmio_read_32(uintptr_t a); void mmio_write_32(uintptr_t a, uint32_t v);
static inline uint16_t mmio_read_16(uintptr_t a) { return *(uint16_t *)a; }
static inline void mmio_write_16(uintptr_t a, uint16_t v) { *(uint16_t *)a = v; }
static inline void mmio_write_64(uintptr_t a, uint64_t v) { memcpy((void *)a, &v, 8); }
extern uint64_t cnt;
#define read_cntpct_el0() (cnt)
#define flush_dcache_range(a, b) ((void)0)
#define dsbsy() ((void)0)
#define zeromem(a, b) memset(a, 0, b)
#define NOTICE(...) ((void)0)
#define WARN(...) ((void)0)
void udelay(uint32_t us);
#define plat_my_core_pos() 0
#define RK_IRQ_MAILBOX0_AP1 94
#define GICV3_IRM_ANY 1
#define INTR_GROUP0 0
#define GIC_HIGHEST_SEC_PRIORITY 0
#define gicv3_disable_interrupt(a, b) ((void)0)
#define gicv3_enable_interrupt(a, b) ((void)0)
#define gicv3_set_spi_routing(a, b, c) ((void)0)
#define gicv3_set_interrupt_group(a, b, c) ((void)0)
#define gicv3_set_interrupt_priority(a, b, c) ((void)0)
int rk_i2c_read_reg(uintptr_t b, uint8_t a, uint8_t r, uint8_t *v);
int rk_i2c_write_reg(uintptr_t b, uint8_t a, uint8_t r, uint8_t v);
typedef struct rk_scmi_clock { const struct rk_ops *clk_ops; int id; } rk_scmi_clock_t;
struct rk_ops { int (*set_rate)(rk_scmi_clock_t *, unsigned long); unsigned long (*get_rate)(rk_scmi_clock_t *); };
rk_scmi_clock_t *rockchip_scmi_get_clock(int a, uint32_t id);
