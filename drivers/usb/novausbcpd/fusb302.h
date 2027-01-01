/*
 * fusb302.h - the USB-C port behind an FCS FUSB302: CC detection, a PD 2.0
 * contract as a 5 V source and DFP, DisplayPort Alt Mode, and the port
 * state machine that turns those into a lane mapping for the USBDP PHY.
 *
 * Plain C with no WDK header: driver.c gives it the chip (I2C), a clock,
 * delays and the VBUS switch through FUSB_OPS; test/ runs it against a
 * simulated chip and partner on the host.
 *
 * The PD and alt mode code is the firmware's (edk2-rk3588 gahingwoo fork,
 * Silicon/Rockchip/Library/Fusb302Lib), which follows mainline Linux
 * tcpm/fusb302.c, tcpm/tcpm.c and typec/altmodes/displayport.c. What is
 * new here: the PD state lives across calls (IrqA too), VBUS goes off when
 * a sink leaves, and a PD session the firmware left running is adopted
 * with Soft_Reset instead of a reset of the chip.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RKUSBCPD_FUSB302_H_
#define RKUSBCPD_FUSB302_H_

#include "usbpd_dp.h"
#include "typec_map.h"

typedef unsigned long long upd_u64;

typedef struct {
    void *Ctx;
    /* One register, or a burst on the FIFO register; nonzero on success. */
    int (*Read)(void *Ctx, upd_u8 Reg, upd_u8 *Val);
    int (*Write)(void *Ctx, upd_u8 Reg, upd_u8 Val);
    int (*ReadBurst)(void *Ctx, upd_u8 Reg, upd_u8 *Buf, upd_u32 Len);
    int (*WriteBurst)(void *Ctx, upd_u8 Reg, const upd_u8 *Buf, upd_u32 Len);
    void (*DelayUs)(void *Ctx, upd_u32 Us);
    upd_u64 (*NowUs)(void *Ctx);
    /* The port's 5 V switch. */
    void (*Vbus)(void *Ctx, int On);
    /* Optional. */
    void (*Log)(void *Ctx, const char *Fmt, ...);
} FUSB_OPS;

typedef enum {
    FusbNoChip = 0,     /* DEVICE_ID not acknowledged */
    FusbI2cError,       /* answered, a later transfer failed */
    FusbOpen,           /* nothing attached */
    FusbSource,         /* the far end shows Rp: a PC, a charger */
    FusbSink,           /* Rd on exactly one line */
    FusbRdBoth          /* Rd on both lines: an accessory */
} FUSB_PARTNER;

typedef struct {
    FUSB_PARTNER Partner;
    int Cc1;            /* sink or source on CC1 (normal); 0: on CC2 (flipped) */
    int RpPresented;    /* left with Rp on the attached line */
    upd_u8 DeviceId;
} FUSB_PROBE;

typedef enum {
    FusbDpNone = 0,
    FusbDpPdInit,
    FusbDpContract,
    FusbDpIdentity,
    FusbDpSvid,
    FusbDpModes,
    FusbDpEntered,
    FusbDpStatus,
    FusbDpConfigured
} FUSB_DP_STEP;

typedef struct {
    FUSB_DP_STEP Step;
    int Configured;
    upd_u32 Pin;            /* UPD_DP_PIN_C/D/E, 0 if none */
    upd_u32 DpLanes;        /* 2 (D), 4 (C, E), 0 */
    int Hpd;                /* the partner's HPD_State */
    int Vconn;
    int VbusCycled;
    int Adopted;            /* the mode was found entered (Soft_Reset path) */
    upd_u32 CapsSent, CapsAcked;
    upd_u32 IdHeader, ModeVdo, StatusVdo, ConfigVdo;
    upd_u32 ObjPos;
    upd_u32 Attentions, IrqHpds;
    /* PD state kept between calls */
    int Cc1;
    int Contract;
    int PowerSink;          /* the partner is the source, we take 5 V */
    int Dfp;                /* our data role: only a DFP enters a mode */
    int FourLanes;          /* pins C and E before D */
    int Entering;           /* the mode was tried as the DFP */
    int Answered;           /* the last VDM got an ACK or NAK: asking again changes nothing */
    upd_u32 PartnerPdo;     /* the source's first PDO */
    upd_u8 TxId;
    signed char RxId;
    upd_u8 IrqA;            /* INTERRUPTA bits read and not yet used */
    upd_u8 DetachCount;
} FUSB_DP;

/* Chip-level steps, exposed for the tests. */
void FusbProbe(const FUSB_OPS *Ops, FUSB_PROBE *P);
int FusbReset(const FUSB_OPS *Ops);
int FusbWatchStart(const FUSB_OPS *Ops);
int FusbWatchPoll(const FUSB_OPS *Ops, upd_u8 *Lines);
/* 1 there, 0 gone, -1 the chip did not answer */
int FusbSinkPresent(const FUSB_OPS *Ops);
int FusbSourcePresent(const FUSB_OPS *Ops);
/* A look for a source from the idle watch: Rd for half a millisecond, then Rp again. */
int FusbSourceLook(const FUSB_OPS *Ops);

/*
 * PD contract and the alt mode for a sink FusbProbe found (Rp presented,
 * VBUS on). AdoptLanes: 0 for a fresh attach; otherwise the PD session was
 * left running by the firmware: Soft_Reset first, and DP Status before
 * Enter Mode; AdoptLanes is what the PHY carries (2 or 4), so Configure is
 * skipped when the pin needs the same. MayCycleVbus: one VBUS off/on is
 * allowed for a partner that gave up on PD.
 */
void FusbDpAltMode(const FUSB_OPS *Ops, const FUSB_PROBE *P, upd_u32 VbusMilliAmps,
                   int VconnSupply, int MayCycleVbus, upd_u32 AdoptLanes, int FourLanes,
                   FUSB_DP *Dp);

/*
 * The same for a source FusbProbe found: a monitor or dock that powers the
 * port, a charger, a PC. We are its sink (5 V, 500 mA) and its UFP; data
 * roles are swapped when it can, then the alt mode is entered as the DFP.
 * AfterHardReset: the source is about to cycle VBUS.
 */
void FusbDpAsSink(const FUSB_OPS *Ops, int Cc1, int AfterHardReset, int FourLanes, FUSB_DP *Dp);
/* The alt mode after a DR_Swap the partner asked for later. */
void FusbDpEnterLate(const FUSB_OPS *Ops, FUSB_DP *Dp);

/* STATUS0 VBUSOK: 5 V on the connector, ours or the partner's. */
int FusbVbusOk(const FUSB_OPS *Ops, int *Present);

#define FUSB_EV_HPD_CHANGED     0x01u
#define FUSB_EV_IRQ_HPD         0x02u
#define FUSB_EV_DETACHED        0x04u
#define FUSB_EV_HARD_RESET      0x08u
#define FUSB_EV_I2C_ERROR       0x10u
#define FUSB_EV_SOFT_RESET      0x20u

/* After FusbDpAltMode: answer what came in, take Attentions, check attach. */
upd_u32 FusbDpService(const FUSB_OPS *Ops, upd_u32 VbusMilliAmps, FUSB_DP *Dp);

/* The INT pin: unmask what wakes the worker (a received message, a hard
 * reset, the comparator), or mask it all again. */
int FusbIrqEnable(const FUSB_OPS *Ops, int On);

/* ---- the port ---- */

typedef enum {
    RkPortOff = 0,      /* no chip, or it stopped answering */
    RkPortIdle,         /* nothing attached, watching */
    RkPortSource,       /* a source attached (we give no VBUS) */
    RkPortSinkUsb,      /* a sink without DisplayPort */
    RkPortSinkDp,       /* DisplayPort Alt Mode entered */
    RkPortFault         /* our VBUS collapsed: off until unplugged */
} RK_PORT_STATE;

typedef struct RK_PORT_ {
    const FUSB_OPS *Ops;
    /*
     * Optional: set the PHY to Map now, before the device gets VBUS. A
     * SuperSpeed device that finds no receiver falls back to USB 2 and
     * does not try again, so the orientation has to be right first.
     */
    void (*PreMap)(void *Ctx, struct RK_PORT_ *Port);
    /*
     * Optional: is a USB device connected to this port's controller, by its
     * port registers? 1 yes, 0 no, -1 cannot be read now.
     */
    int (*UsbDevice)(void *Ctx, struct RK_PORT_ *Port);
    int SinkRole;           /* take power from a monitor or dock */
    int FourLanes;
    upd_u32 VbusMilliAmps;
    int VconnSupply;
    int UseIrq;
    RK_PORT_STATE State;
    FUSB_PROBE Probe;
    FUSB_DP Dp;
    UDP_TYPEC_MAP Map;      /* what the port wants (valid for a sink) */
    UDP_TYPEC_MAP PhyMap;   /* what the PHY has (RkPortPhyApplied) */
    int PhyMapValid;
    int VbusOn;
    int VbusSeen;           /* VBUSOK since we switched it on */
    upd_u8 VbusLow;
    upd_u8 IdlePolls;
    upd_u8 LateTries;       /* PD tried again on a silent sink */
    upd_u8 AttachResets;    /* Hard Resets from this partner */
    upd_u64 LastTry;
    upd_u64 VbusOnAt;       /* when the sink got our VBUS */
    upd_u64 HoldUntil;      /* idle with VBUS on: a starting monitor may come back */
    upd_u64 CutAfter;       /* VBUS off and on only after this */
    int AtStart;            /* plugged in, with VBUS, before this driver started */
    int UsbSeen;            /* ... and a USB device was connected since */
    upd_u8 UsbNone;         /* looks in a row without one */
    int PdSeen, CutDone;    /* since VBUS came on: PD was acknowledged; VBUS was cycled */
    upd_u8 IgnoreLines;
    upd_u8 GoneCount;
    upd_u32 Generation;     /* +1 on every change a display driver cares about */
    upd_u32 Attaches, Detaches, Adoptions, HardResets, VbusFaults, VbusCuts, SilentCuts;
} RK_PORT;

#define RK_PORT_EV_CHANGED      0x01u   /* State, Dp or HPD changed: tell the display driver */
#define RK_PORT_EV_MAP          0x02u   /* Map differs from PhyMap: remap the PHY, then RkPortPhyApplied */
#define RK_PORT_EV_HPD          0x04u   /* HPD (DP configured) changed */
#define RK_PORT_EV_IRQ_HPD      0x08u
#define RK_PORT_EV_DETACHED     0x10u

void RkPortInit(RK_PORT *Port, const FUSB_OPS *Ops, upd_u32 VbusMilliAmps, int VconnSupply, int UseIrq);
/* What the PHY carries now (read from the hardware by the driver); Valid 0
 * when it could not be read (the PMA held in reset). */
void RkPortSetPhyMap(RK_PORT *Port, const UDP_TYPEC_MAP *Map, int Valid);
/* First look: adopt the firmware's PD session, or probe as at boot. */
upd_u32 RkPortStart(RK_PORT *Port);
/* One step of the worker: about every 50..250 ms (RkPortPollMs). */
upd_u32 RkPortPoll(RK_PORT *Port);
upd_u32 RkPortPollMs(const RK_PORT *Port);
void RkPortPhyApplied(RK_PORT *Port);
int RkPortCycleVbus(RK_PORT *Port);    /* a USB device without PD that came up on the wrong lanes */
/* The SuperSpeed pairs are in use: a device, a dock or a monitor. */
int RkPortDevice(const RK_PORT *Port);
const char *RkPortStateName(RK_PORT_STATE S);

#endif /* RKUSBCPD_FUSB302_H_ */
