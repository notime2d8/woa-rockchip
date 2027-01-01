// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
//
// rkclock's decisions, without any hardware: which speeds exist, which of
// them a setting may ask for, and how heat takes them away and gives them
// back. Plain C; hosttest/policy_test.c runs it on the PC.
#pragma once

#define RKCLOCK_GPU_NORMAL  900   // more needs the unit's bit in High
#define RKCLOCK_NPU_NORMAL  800
#define RKCLOCK_HIGH_GPU    1
#define RKCLOCK_HIGH_NPU    2

#define CP_PLL_MAX  750      // up to here the clock is a divided PLL, above it a ring oscillator
#define CP_GPU_MAX  1000
#define CP_GPU_OLD  900      // the most with firmware that does not tell its own
#define CP_NPU_MAX  1000
#define CP_NPU_UV   850000   // what CP_NPU_MAX needs

#define CP_WARM_MC     85000    // one speed down every CP_DOWN_TICKS
#define CP_HOT_MC      95000    // the slowest at once
#define CP_COOL_MC     78000    // one speed up after CP_UP_TICKS below this
#define CP_DOWN_TICKS  2        // ticks are seconds
#define CP_UP_TICKS    10
#define CP_BLIND_TICKS 5        // no temperature for this long: CP_BLIND_MHZ at most
#define CP_BLIND_MHZ   600

static const unsigned int CpRates[] = { 300, 400, 600, 750, 800, 900, 1000 };
#define CP_RATES  (sizeof (CpRates) / sizeof (CpRates[0]))

typedef struct {
  unsigned int    Cap;      // MHz; the top while nothing is hot
  unsigned int    Ticks;    // since the last step, or since it got cool
  unsigned int    Blind;
} CP_HEAT;

static __inline int CpIndex (unsigned int Mhz)
{
  int  i;

  for (i = 0; i < (int)CP_RATES; i++) {
    if (CpRates[i] == Mhz) {
      return i;
    }
  }

  return -1;
}

// The fastest a setting may ask for with these bits in High.
static __inline unsigned int CpLimit (int IsGpu, unsigned int High)
{
  if (IsGpu) {
    return (High & RKCLOCK_HIGH_GPU) ? CP_GPU_MAX : RKCLOCK_GPU_NORMAL;
  }

  return (High & RKCLOCK_HIGH_NPU) ? CP_NPU_MAX : RKCLOCK_NPU_NORMAL;
}

// 0 is automatic and always allowed.
static __inline int CpAllowed (int IsGpu, unsigned int Mhz, unsigned int High)
{
  return (Mhz == 0) || ((CpIndex (Mhz) >= 0) && (Mhz <= CpLimit (IsGpu, High)));
}

// The GPU's fastest speed. Fastest: what the firmware answered, 0 when it refused.
static __inline unsigned int CpGpuMax (unsigned int Fastest)
{
  return ((CpIndex (Fastest) >= 0) && (Fastest <= CP_GPU_MAX)) ? Fastest : CP_GPU_OLD;
}

// The NPU's fastest speed. Its supply stays where the firmware set it. The
// firmware that knows its ring oscillator is also the one that sets CP_NPU_UV;
// older ones have only the PLL for it.
static __inline unsigned int CpNpuMax (unsigned int Microvolts)
{
  return (Microvolts >= CP_NPU_UV) ? CP_NPU_MAX : CP_PLL_MAX;
}

// A CPU cluster's clock from its registers: either the ring oscillator, which
// the chip counts in MHz, or 1188 MHz divided (the two lowest speeds).
//   Path: 2 the ring, 0 the divided clock; Source: 0 24 MHz, 1 the 1188
static __inline unsigned int CpClusterMhz (unsigned int Path, unsigned int Source, unsigned int Div, unsigned int Count)
{
  Count &= 0x3FFF;
  if (Path == 2) {
    return ((Count >= 200) && (Count <= 3000)) ? Count : 0;   // else not counted yet
  }

  return (Path != 0) ? 0 : (Source == 0) ? 24 : (Source == 1) ? 1188 / (Div + 1) : 0;
}

static __inline unsigned int CpBigMhz (unsigned int Sel0, unsigned int Count)
{
  return CpClusterMhz ((Sel0 >> 13) & 3, (Sel0 >> 6) & 3, (Sel0 >> 8) & 0x1F, Count);
}

static __inline unsigned int CpLittleMhz (unsigned int Sel5, unsigned int Sel6, unsigned int Count)
{
  return CpClusterMhz ((Sel6 >> 5) & 3, (Sel5 >> 14) & 3, Sel6 & 0x1F, Count);
}

// Windows' power modes, in the order the panel lists them.
#define CP_POWERSAVE    0
#define CP_BALANCED     1
#define CP_PERFORMANCE  2

// What the GPU is to run at: the profile's own speed, or the chosen one, which
// Powersave still limits.
static __inline unsigned int CpGpuGoal (unsigned int Profile, unsigned int Want, unsigned int High, unsigned int Max)
{
  unsigned int  Goal = Want;

  if (Profile == CP_POWERSAVE) {
    Goal = ((Want != 0) && (Want < 400)) ? Want : 400;
  } else if (Want == 0) {
    Goal = (Profile == CP_PERFORMANCE) ? CpLimit (1, High) : RKCLOCK_GPU_NORMAL;
  }

  return Goal < Max ? Goal : Max;
}

// The NPU's automatic speed: slow while it has nothing to do.
#define CP_NPU_IDLE    300
#define CP_NPU_BUSY    750    // the fastest that needs no ring; faster ones gained nothing in a chat model
#define CP_QUIET_MS    3000

typedef struct {
  unsigned int    Quiet;    // ms without work
  int             Busy;
} CP_LOAD;

// Busy until it has been quiet for a while; so it is, too, where nobody knows.
static __inline void CpLoadReset (CP_LOAD *L)
{
  L->Quiet = 0;
  L->Busy  = 1;
}

// Work: 1 there was some since the step before, 0 none, anything else not
// known, which changes nothing. Elapsed: ms since the step before.
static __inline int CpLoadStep (CP_LOAD *L, unsigned int Work, unsigned int Elapsed)
{
  if (Work == 1) {
    L->Busy  = 1;
    L->Quiet = 0;
  } else if ((Work == 0) && L->Busy) {
    L->Quiet += Elapsed;
    if (L->Quiet >= CP_QUIET_MS) {
      L->Busy  = 0;
      L->Quiet = 0;
    }
  }

  return L->Busy;
}

static __inline void CpHeatReset (CP_HEAT *H)
{
  H->Cap   = CpRates[CP_RATES - 1];
  H->Ticks = 0;
  H->Blind = 0;
}

// Once a second. Want: the speed to aim at (not 0). Returns the speed to run at.
static __inline unsigned int CpHeatStep (CP_HEAT *H, unsigned int Want, int Valid, int MilliC)
{
  unsigned int  Now = Want < H->Cap ? Want : H->Cap;
  int           i   = CpIndex (Now);

  if (!Valid) {
    if (H->Blind < CP_BLIND_TICKS) {
      H->Blind++;
    } else if (H->Cap > CP_BLIND_MHZ) {
      H->Cap   = CP_BLIND_MHZ;
      H->Ticks = 0;
    }

    return Want < H->Cap ? Want : H->Cap;
  }

  H->Blind = 0;
  if (MilliC >= CP_HOT_MC) {
    H->Cap   = CpRates[0];
    H->Ticks = 0;
  } else if (MilliC >= CP_WARM_MC) {
    if (++H->Ticks >= CP_DOWN_TICKS) {
      H->Cap   = CpRates[i > 0 ? i - 1 : 0];
      H->Ticks = 0;
    }
  } else if ((MilliC < CP_COOL_MC) && (H->Cap < CpRates[CP_RATES - 1])) {
    if (++H->Ticks >= CP_UP_TICKS) {
      H->Cap   = CpRates[CpIndex (H->Cap) + 1];
      H->Ticks = 0;
    }
  } else {
    H->Ticks = 0;
  }

  return Want < H->Cap ? Want : H->Cap;
}

// Whether the clock still runs where it was put. The graphics driver sets
// 750 MHz (or 594) by itself when it starts or restarts. Up to 750 the clock
// is a divided PLL and reads exactly; faster ones come from a ring whose real
// rate is the chip's own, so there only a PLL's value says it was moved, or
// none at all: the ring stops when its unit loses power, and stays stopped.
static __inline int CpMoved (unsigned int Set, unsigned int Now)
{
  static const unsigned int  Pll[] = { 297, 396, 594, 750 };
  int                        i;

  for (i = 0; i < 4; i++) {
    if (Now == Pll[i]) {
      return CpIndex (Set) != i;
    }
  }

  return (Set <= 750) || (Now == 0);
}

// Whether a clock just set does what was asked: it runs, and no more than 5%
// faster, as the firmware allows the ring. A firmware that does not know the
// chip may give 970 MHz for 900.
static __inline int CpAsAsked (unsigned int Set, unsigned int Now)
{
  return (Now != 0) && (Now <= Set + Set / 20);
}

// mainline rockchip_thermal.c rk3588_code_table; 0 for no usable reading
static __inline int CpTsadc (unsigned int Code, int *MilliC)
{
  if ((Code > 0x1FF) || (Code < 215)) {
    return 0;
  }

  if (Code <= 285) {
    *MilliC = -40000 + (int)(65000 * (Code - 215) / 70);
  } else if (Code <= 350) {
    *MilliC = 25000 + (int)(60000 * (Code - 285) / 65);
  } else if (Code <= 395) {
    *MilliC = 85000 + (int)(40000 * (Code - 350) / 45);
  } else {
    *MilliC = 125000;
  }

  return 1;
}
