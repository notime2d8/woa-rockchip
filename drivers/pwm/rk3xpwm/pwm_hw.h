/** @file
 *
 *  rk3xpwm: periods, duty cycles and the channel registers, without Windows
 *  (hosttest/ runs this against a simulated channel).
 *
 *  One channel of the RK3588's PWM ("rockchip,rk3328-pwm" in Linux's
 *  pwm-rockchip.c, whose order of writes this follows):
 *    +0x4 PERIOD_HPR  period in clock cycles
 *    +0x8 DUTY_LPR    active part of it
 *    +0xC CTRL        [0] enable, [2:1] mode (1 continuous), [3] duty
 *                     polarity, [4] level while disabled, [6] lock
 *
 *  The includer defines PWM_RD (Ctx, Offset), PWM_WR (Ctx, Offset, Value)
 *  and PWM_STALL_US (Us).
 *
 *  Copyright (c) 2026, Notime2d8
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/
#pragma once

#define PWM_REG_PERIOD  0x4u
#define PWM_REG_DUTY    0x8u
#define PWM_REG_CTRL    0xCu

#define PWM_CTRL_ENABLE         0x01u
#define PWM_CTRL_CONTINUOUS     0x02u
#define PWM_CTRL_DUTY_HIGH      0x08u
#define PWM_CTRL_INACTIVE_HIGH  0x10u
#define PWM_CTRL_LOCK           0x40u

// What programs may ask for, in picoseconds: 1 MHz to 0.1 Hz.
#define PWM_MIN_PERIOD_PS  1000000ull
#define PWM_MAX_PERIOD_PS  10000000000000ull

typedef struct {
  unsigned long long    PeriodPs;     // asked for, within the limits above
  unsigned long long    Percentage;   // 0 .. 2^64-1
  int                   ActiveLow;
} PWM_WAVE;

// RateKhz up to 1000000 keeps PeriodPs * RateKhz within 64 bits.
static __inline unsigned int
PwmPeriodCycles (
  unsigned long long  PeriodPs,
  unsigned int        RateKhz
  )
{
  return (unsigned int)((PeriodPs * RateKhz + 500000000ull) / 1000000000ull);
}

static __inline unsigned long long
PwmCyclesToPs (
  unsigned int  Cycles,
  unsigned int  RateKhz
  )
{
  return ((unsigned long long)Cycles * 1000000000ull + RateKhz / 2) / RateKhz;
}

// The nearest number of cycles; 0 and all of them only when asked for or nearest.
static __inline unsigned int
PwmDutyCycles (
  unsigned long long  Percentage,
  unsigned int        PeriodCycles
  )
{
  return (unsigned int)(((Percentage >> 32) * PeriodCycles + 0x80000000ull) >> 32);
}

static __inline unsigned int
PwmCtrl (
  const PWM_WAVE  *Wave
  )
{
  return PWM_CTRL_CONTINUOUS | (Wave->ActiveLow ? PWM_CTRL_INACTIVE_HIGH : PWM_CTRL_DUTY_HIGH);
}

// Moves a stopped channel's output to the inactive level.  The channel takes
// a new polarity only while it runs, so it runs for a moment with no active
// part: the output goes to that level once, without a pulse.
static __inline void
PwmHwRest (
  void            *Ctx,
  const PWM_WAVE  *Wave
  )
{
  PWM_WR (Ctx, PWM_REG_PERIOD, 24);
  PWM_WR (Ctx, PWM_REG_DUTY, 0);
  PWM_WR (Ctx, PWM_REG_CTRL, PwmCtrl (Wave) | PWM_CTRL_ENABLE);
  PWM_STALL_US (5);
  PWM_WR (Ctx, PWM_REG_CTRL, PwmCtrl (Wave));
  (void)PWM_RD (Ctx, PWM_REG_CTRL);
}

// Everything but the enable: the output, once the pin is switched to it,
// rests at the inactive level.
static __inline void
PwmHwPrepare (
  void            *Ctx,
  const PWM_WAVE  *Wave,
  unsigned int    RateKhz
  )
{
  unsigned int  Period = PwmPeriodCycles (Wave->PeriodPs, RateKhz);

  PwmHwRest (Ctx, Wave);
  PWM_WR (Ctx, PWM_REG_PERIOD, Period);
  PWM_WR (Ctx, PWM_REG_DUTY, PwmDutyCycles (Wave->Percentage, Period));
}

static __inline void
PwmHwEnable (
  void            *Ctx,
  const PWM_WAVE  *Wave
  )
{
  PWM_WR (Ctx, PWM_REG_CTRL, PwmCtrl (Wave) | PWM_CTRL_ENABLE);
}

// A running channel takes period and duty together at its next period; the
// lock needs 10 cycles (10 MHz or faster: 1 us).
static __inline void
PwmHwUpdate (
  void            *Ctx,
  const PWM_WAVE  *Wave,
  unsigned int    RateKhz
  )
{
  unsigned int  Period = PwmPeriodCycles (Wave->PeriodPs, RateKhz);
  unsigned int  Ctrl   = PwmCtrl (Wave) | PWM_CTRL_ENABLE;

  PWM_WR (Ctx, PWM_REG_CTRL, Ctrl | PWM_CTRL_LOCK);
  PWM_WR (Ctx, PWM_REG_PERIOD, Period);
  PWM_WR (Ctx, PWM_REG_DUTY, PwmDutyCycles (Wave->Percentage, Period));
  PWM_STALL_US (1);
  PWM_WR (Ctx, PWM_REG_CTRL, Ctrl);
}

static __inline void
PwmHwDisable (
  void            *Ctx,
  const PWM_WAVE  *Wave
  )
{
  PWM_WR (Ctx, PWM_REG_CTRL, PwmCtrl (Wave));
  (void)PWM_RD (Ctx, PWM_REG_CTRL);
}
