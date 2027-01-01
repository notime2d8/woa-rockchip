/*
 * test.c - rkusbcpd's port, PD and alt mode code against a simulated
 * FUSB302 and partner, and the PHY remap against fake registers.
 *
 *   make -C drivers/usb/rkusbcpd/test run
 *
 * The chip model: SWITCHES0/1, MEASURE, the comparator and BC_LVL from the
 * partner's termination (Rd, Rp, Ra, open), the TX FIFO tokens decoded
 * into messages, the partner's GoodCRC (TX_SUCCESS) and answers queued in
 * the RX FIFO with GoodCRCs between them, INTERRUPTA clear-on-read, Hard
 * Reset. The partner: a PD 2.0 sink that requests 5 V, answers Discover
 * Identity/SVIDs/Modes, Enter Mode, DP Status and Configure, Soft_Reset,
 * and sends Attentions when told to.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fusb302.h"
#include "../udphy.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- partner ---- */

enum { T_OPEN, T_SINK, T_SOURCE };

typedef struct {
    int Type;           /* T_* */
    int Cc1;            /* attached on CC1 */
    int Ra;             /* Ra on the other line (e-marked cable / VCONN-powered) */
    int Pd;             /* speaks PD */
    int IgnoreSoftReset;
    upd_u32 ModeVdo;    /* DP capabilities; 0: no DP */
    int HpdHigh;
    /* PD state */
    int Contract, Entered;
    upd_u32 Pin;
    upd_u8 TxId;
    int LastRxId;       /* our last MessageID seen, -1 none */
    int Vbus;
    /* what we sent */
    upd_u32 Vdm[64];
    int NVdm;
    int SoftResets, HardResets, Caps, Requests;
    /* a source: a monitor, a dock, a charger, a PC */
    int SrcVbus;
    int ExtVbus;        /* 5 V from elsewhere */
    int Drd;            /* accepts our DR_Swap */
    int SwapsItself;    /* sends DR_Swap after the contract */
    int SwapSent, Ufp, OurDrSwaps;
    upd_u64 RdSince, VbusAt, CapsAt, SwapAt;
    int Drp;            /* toggles until something sticks */
    upd_u64 PdFrom;     /* the PD controller answers from here */
    /* a monitor that lives on our VBUS: it starts when that comes on */
    int BusPowered;
    upd_u32 PdMs, TalkMs, GapMs, GapLenMs;  /* after VBUS: GoodCRCs, answers; CC let go */
    upd_u64 TalkFrom, GapFrom, GapTo;
    int Starts, Impatient;                  /* Impatient: a Hard Reset 600 ms after PdFrom without a contract */
    upd_u64 ResetAt;
} PARTNER;

/* ---- chip ---- */

typedef struct {
    upd_u8 Reg[0x44];
    upd_u8 Rx[512];
    int RxHead, RxTail;
    upd_u8 IrqA;
    upd_u64 Now;
    int Vbus;
    int VbusCycles;
    int Shorted;        /* our 5 V collapsed */
    int BackFeed;       /* our VBUS switched on against theirs */
    int PreMaps, PreMapVbus;
    upd_u32 Slow;       /* extra us per transfer */
    int Stuck;          /* the RX FIFO never reads empty */
    int I2cDead;        /* no transfer on the bus works */
    int FailRead;       /* this many reads from now, one read fails; 0 = none */
    int Reads;          /* reads so far */
    PARTNER *P;
    int Verbose;
} SIM;

static SIM S;
static PARTNER Pt;

static void RxPush(upd_u8 b) { S.Rx[S.RxTail++ % sizeof(S.Rx)] = b; }

static void RxMsg(upd_u16 Hdr, const upd_u32 *Obj, upd_u32 N)
{
    RxPush(0xE0);
    RxPush((upd_u8)Hdr);
    RxPush((upd_u8)(Hdr >> 8));
    for (upd_u32 i = 0; i < N; i++) {
        RxPush((upd_u8)Obj[i]); RxPush((upd_u8)(Obj[i] >> 8));
        RxPush((upd_u8)(Obj[i] >> 16)); RxPush((upd_u8)(Obj[i] >> 24));
    }
    for (int i = 0; i < 4; i++)
        RxPush(0xCC);   /* CRC */
}

/* The sink's header: UFP, sink, PD 2.0. */
static upd_u16 PHdr(upd_u32 Type, upd_u32 N)
{
    upd_u16 h = (upd_u16)((Type & 0x1F) | (1u << 6) | ((Pt.TxId & 7u) << 9) | ((N & 7u) << 12));
    Pt.TxId = (upd_u8)((Pt.TxId + 1) & 7);
    return h;
}

static void PSend(upd_u32 Type, const upd_u32 *Obj, upd_u32 N) { RxMsg(PHdr(Type, N), Obj, N); }
static void PCtrl(upd_u32 Type) { PSend(Type, NULL, 0); }

static void PVdmAns(upd_u32 Req, upd_u32 CmdType, const upd_u32 *Vdo, upd_u32 N)
{
    upd_u32 o[7];
    o[0] = (Req & ~(3u << 6)) | (CmdType << 6);
    for (upd_u32 i = 0; i < N; i++)
        o[1 + i] = Vdo[i];
    PSend(PD_DATA_VENDOR_DEF, o, 1 + N);
}

static upd_u32 PStatus(void)
{
    return UPD_DP_CON_UFP_D | (Pt.HpdHigh ? UPD_DP_STATUS_HPD : 0);
}

/* The partner received one of our messages (after its GoodCRC). */
static void PartnerRx(upd_u16 Hdr, const upd_u32 *Obj, upd_u32 N)
{
    upd_u32 type = UpdHdrType(Hdr), id = UpdHdrMsgId(Hdr);

    if (S.Now < Pt.TalkFrom)
        return;     /* acknowledged by the chip, nobody behind it yet */
    if (UpdIsCtrl(Hdr, PD_CTRL_SOFT_RESET)) {
        Pt.SoftResets++;
        if (Pt.IgnoreSoftReset)
            return;
        Pt.TxId = 0;
        Pt.LastRxId = -1;
        Pt.Contract = 0;
        PCtrl(PD_CTRL_ACCEPT);
        return;
    }
    if ((int)id == Pt.LastRxId)
        return;     /* a retransmission */
    Pt.LastRxId = (int)id;
    if (N == 0) {
        if (type == PD_CTRL_PS_RDY)
            Pt.Contract = 1;
        if (type == PD_CTRL_ACCEPT && Pt.SwapSent)
            Pt.Ufp = 1;
        if (type == PD_CTRL_DR_SWAP) {
            Pt.OurDrSwaps++;
            PCtrl(Pt.Drd ? PD_CTRL_ACCEPT : PD_CTRL_REJECT);
            Pt.Ufp = Pt.Drd;
        }
        return;
    }
    if (Pt.Type == T_SOURCE && type == PD_DATA_REQUEST) {
        CHECK(!(Hdr & (1u << 8)));
        CHECK(((Obj[0] >> 28) & 7) == 1 && (Obj[0] & 0x3FF) <= 50);
        Pt.Requests++;
        PCtrl(PD_CTRL_ACCEPT);
        PCtrl(PD_CTRL_PS_RDY);
        Pt.Contract = 1;
        Pt.SwapAt = S.Now + 20000;
        return;
    }
    if (type == PD_DATA_VENDOR_DEF)
        CHECK(Hdr & (1u << 5));         /* only a DFP discovers */
    if (type == PD_DATA_SOURCE_CAP) {
        Pt.Caps++;
        /* object 1, 500 mA operating and max */
        upd_u32 rdo = (1u << 28) | (50u << 10) | 50u;
        Pt.Requests++;
        PSend(PD_DATA_REQUEST, &rdo, 1);
        return;
    }
    if (type == PD_DATA_VENDOR_DEF) {
        upd_u32 v = Obj[0], cmd = UpdVdmCmd(v), svid = UpdVdmSvid(v), vdo[4];
        if (Pt.NVdm < 64)
            Pt.Vdm[Pt.NVdm++] = v;
        if (!Pt.ModeVdo) {
            PVdmAns(v, UPD_VDM_NAK, NULL, 0);
            return;
        }
        if (svid == UPD_SVID_PD && cmd == UPD_VDM_DISC_IDENT) {
            vdo[0] = (1u << 26) | 0x1234; vdo[1] = 0; vdo[2] = 0x56780001;
            PVdmAns(v, UPD_VDM_ACK, vdo, 3);
        } else if (svid == UPD_SVID_PD && cmd == UPD_VDM_DISC_SVID) {
            vdo[0] = (UPD_SVID_DP << 16) | 0x0000;
            PVdmAns(v, UPD_VDM_ACK, vdo, 1);
        } else if (svid == UPD_SVID_DP && cmd == UPD_VDM_DISC_MODES) {
            PVdmAns(v, UPD_VDM_ACK, &Pt.ModeVdo, 1);
        } else if (svid == UPD_SVID_DP && cmd == UPD_VDM_ENTER_MODE) {
            Pt.Entered = 1;
            PVdmAns(v, UPD_VDM_ACK, NULL, 0);
        } else if (svid == UPD_SVID_DP && cmd == UPD_VDM_DP_STATUS) {
            if (!Pt.Entered) {
                PVdmAns(v, UPD_VDM_NAK, NULL, 0);
            } else {
                vdo[0] = PStatus();
                PVdmAns(v, UPD_VDM_ACK, vdo, 1);
            }
        } else if (svid == UPD_SVID_DP && cmd == UPD_VDM_DP_CONFIG) {
            if (!Pt.Entered) {
                PVdmAns(v, UPD_VDM_NAK, NULL, 0);
            } else {
                Pt.Pin = (Obj[1] >> 8) & 0xFF;
                PVdmAns(v, UPD_VDM_ACK, NULL, 0);
            }
        } else {
            PVdmAns(v, UPD_VDM_NAK, NULL, 0);
        }
    }
}

static void PartnerAttention(int Hpd, int IrqHpd)
{
    upd_u32 o[2];
    Pt.HpdHigh = Hpd;
    o[0] = UpdVdmHeader(UPD_SVID_DP, UPD_VDM_ATTENTION, 1, UPD_VDM_REQ);
    o[1] = PStatus() | (IrqHpd ? UPD_DP_STATUS_IRQ_HPD : 0);
    PSend(PD_DATA_VENDOR_DEF, o, 2);
}

/* Reset of the partner's PD (VBUS gone, Hard Reset). */
static void PartnerPdReset(void)
{
    Pt.Contract = 0;
    Pt.Entered = 0;
    Pt.Pin = 0;
    Pt.TxId = 0;
    Pt.LastRxId = -1;
    Pt.Ufp = Pt.SwapSent = 0;
}

static int OurRd(void)
{
    return (S.Reg[0x02] & 0x03) == 0x03 && !(S.Reg[0x02] & 0xC0);
}

/* A source in time: VBUS 250 ms after it sees Rd, then capabilities. */
static void SourceTick(void)
{
    if (Pt.BusPowered && Pt.Impatient && Pt.ResetAt && S.Now >= Pt.ResetAt) {
        Pt.ResetAt = 0;
        if (!Pt.Contract) {
            PartnerPdReset();
            S.IrqA |= 0x01;
        }
    }
    if (Pt.Drp) {
        int phase = (int)((S.Now / 60000) & 1) ? T_SINK : T_SOURCE;
        if (phase == T_SINK && (S.Reg[0x02] & 0xC0)) {
            Pt.Type = T_SINK;
            Pt.Drp = 0;
            return;
        }
        Pt.Type = phase;
        if (phase == T_SOURCE && OurRd() && Pt.RdSince && S.Now - Pt.RdSince > 100000)
            Pt.Drp = 0;
    }
    if (Pt.Type != T_SOURCE) {
        Pt.SrcVbus = Pt.ExtVbus;
        return;
    }
    if (!OurRd()) {
        if (Pt.RdSince && S.Now - Pt.RdSince > 20000 && (S.Reg[0x02] & 0xC0)) {
            Pt.RdSince = 0;
            Pt.SrcVbus = 0;
            PartnerPdReset();
        }
        return;
    }
    if (!Pt.RdSince) {
        Pt.RdSince = S.Now;
        Pt.VbusAt = S.Now + 250000;
        Pt.CapsAt = Pt.VbusAt + 150000;
    }
    if (Pt.VbusAt)
        Pt.SrcVbus = S.Now >= Pt.VbusAt || (Pt.HardResets && S.Now < Pt.VbusAt - 800000);
    if (Pt.Pd && Pt.SrcVbus && !Pt.Contract && S.Now >= Pt.CapsAt && (S.Reg[0x03] & 4)) {
        upd_u32 pdo = UPD_PDO_USB_COMM | (Pt.Drd ? UPD_PDO_DATA_SWAP : 0) | (100u << 10) | 300u;
        Pt.CapsAt = S.Now + 150000;
        Pt.Caps++;
        PSend(PD_DATA_SOURCE_CAP, &pdo, 1);
    }
    if (Pt.Contract && Pt.SwapsItself && !Pt.SwapSent && !Pt.Ufp && S.Now >= Pt.SwapAt) {
        Pt.SwapSent = 1;
        PCtrl(PD_CTRL_DR_SWAP);
    }
}

/* ---- chip registers ---- */

static int PartnerOnCc(int Cc1Line)
{
    if (S.Now >= Pt.GapFrom && S.Now < Pt.GapTo)
        return 0;
    return Pt.Type != T_OPEN && (Pt.Cc1 == Cc1Line);
}

/* The comparator and BC_LVL for the measured line. */
static upd_u8 Status0(void)
{
    upd_u8 sw0 = S.Reg[0x02], mdac = S.Reg[0x04] & 0x3F, st = 0;
    int cc1 = (sw0 & 0x04) != 0, cc2 = (sw0 & 0x08) != 0;
    int line1;
    int pu;
    int mv;

    if ((S.Reg[0x0B] & 0x0F) && ((S.Vbus && !S.Shorted) || Pt.SrcVbus))
        st |= 0x80;
    if (!cc1 && !cc2)
        return st;
    line1 = cc1;
    pu = line1 ? (sw0 & 0x40) : (sw0 & 0x80);
    if (pu) {
        /* our Rp (80 uA) into what is on the line */
        if (PartnerOnCc(line1) && Pt.Type == T_SINK)
            mv = 410;               /* Rd 5.1k */
        else if (Pt.Type != T_OPEN && !PartnerOnCc(line1) && Pt.Ra)
            mv = 80;                /* Ra 1k */
        else
            mv = 3000;              /* open */
        if (mv > (mdac + 1) * 42)
            st |= 0x20;
    } else {
        /* our Rd: BC_LVL from a source's Rp */
        if (PartnerOnCc(line1) && Pt.Type == T_SOURCE)
            st |= 2;
    }
    return st;
}

static int Pending(void) { return S.RxHead != S.RxTail; }

/* A message we transmitted, from the FIFO tokens. */
static void TxFifo(const upd_u8 *b, upd_u32 len)
{
    upd_u32 i = 0;
    upd_u8 sw0 = S.Reg[0x02], sw1 = S.Reg[0x03];
    int txcc1 = (sw1 & 1) != 0, txcc2 = (sw1 & 2) != 0;
    int heard;

    while (i < len && (b[i] & 0xE0) != 0x80)    /* PACKSYM */
        i++;
    if (i >= len)
        return;
    upd_u32 bytes = b[i] & 0x1F;
    upd_u16 hdr = (upd_u16)(b[i + 1] | (b[i + 2] << 8));
    upd_u32 n = (bytes - 2) / 4, obj[7];
    for (upd_u32 k = 0; k < n; k++)
        obj[k] = b[i + 3 + 4 * k] | ((upd_u32)b[i + 4 + 4 * k] << 8) |
                 ((upd_u32)b[i + 5 + 4 * k] << 16) | ((upd_u32)b[i + 6 + 4 * k] << 24);
    (void)sw0;
    heard = (Pt.Type == T_SINK ? Pt.Vbus : Pt.Type == T_SOURCE && Pt.SrcVbus) && Pt.Pd &&
            S.Now >= Pt.PdFrom &&
            ((Pt.Cc1 && txcc1) || (!Pt.Cc1 && txcc2));
    if (!heard) {
        S.IrqA |= 0x10;     /* RETRYFAIL */
        return;
    }
    /* the partner's GoodCRC, then its answer */
    RxMsg((upd_u16)(PD_CTRL_GOODCRC | (1u << 6) | ((UpdHdrMsgId(hdr)) << 9)), NULL, 0);
    S.IrqA |= 0x04;         /* TX_SUCCESS */
    if (S.Verbose)
        printf("  tx hdr 0x%04x n %u obj0 0x%08x\n", hdr, n, n ? obj[0] : 0);
    PartnerRx(hdr, obj, n);
}

static int SimRead(void *c, upd_u8 r, upd_u8 *v)
{
    (void)c;
    S.Now += 50 + S.Slow;
    SourceTick();
    if (Pt.Type == -1 || S.I2cDead)
        return 0;
    S.Reads++;
    if (S.FailRead && --S.FailRead == 0)
        return 0;
    switch (r) {
    case 0x01: *v = 0x91; break;
    case 0x40: *v = Status0(); break;
    case 0x41: *v = Pending() || S.Stuck ? 0 : 0x20; break;
    case 0x3E: *v = S.IrqA; S.IrqA = 0; break;
    case 0x3F: case 0x42: *v = 0; break;
    case 0x43: *v = Pending() ? S.Rx[S.RxHead++ % sizeof(S.Rx)] : 0; break;
    default: *v = r < sizeof(S.Reg) ? S.Reg[r] : 0; break;
    }
    return 1;
}

static int SimWrite(void *c, upd_u8 r, upd_u8 v)
{
    (void)c;
    S.Now += 50 + S.Slow;
    if (Pt.Type == -1 || S.I2cDead)
        return 0;
    if (r == 0x0C && (v & 1)) {             /* software reset */
        memset(S.Reg, 0, sizeof(S.Reg));
        S.Reg[0x02] = 0x03;
        S.Reg[0x06] = 0x24;
        S.RxHead = S.RxTail = 0;
        S.IrqA = 0;
        return 1;
    }
    if (r == 0x09 && (v & 0x40)) {          /* SEND_HARD_RESET */
        Pt.HardResets++;
        PartnerPdReset();
        Pt.VbusAt = S.Now + 830000;
        Pt.CapsAt = Pt.VbusAt + 150000;
        S.IrqA |= 0x08;
        S.Reg[r] = (upd_u8)(v & ~0x40);
        return 1;
    }
    if (r == 0x07 && (v & 0x04)) {          /* RX flush */
        S.RxHead = S.RxTail = 0;
        v &= (upd_u8)~0x04;
    }
    if (r == 0x06)
        v &= (upd_u8)~0x40;                 /* TX flush self-clears */
    if (r < sizeof(S.Reg))
        S.Reg[r] = v;
    return 1;
}

static int SimReadBurst(void *c, upd_u8 r, upd_u8 *b, upd_u32 n)
{
    for (upd_u32 i = 0; i < n; i++)
        if (!SimRead(c, r, &b[i]))
            return 0;
    return 1;
}

static int SimWriteBurst(void *c, upd_u8 r, const upd_u8 *b, upd_u32 n)
{
    (void)c;
    S.Now += 50 * n;
    if (Pt.Type == -1 || S.I2cDead)
        return 0;
    if (r == 0x43)
        TxFifo(b, n);
    return 1;
}

static void SimDelay(void *c, upd_u32 us) { (void)c; S.Now += us; }
static upd_u64 SimNow(void *c) { (void)c; return S.Now; }

static void SimVbus(void *c, int on)
{
    (void)c;
    if (on && Pt.SrcVbus)
        S.BackFeed++;
    if (S.Vbus && !on) {
        S.VbusCycles++;
        PartnerPdReset();
    }
    if (on && !S.Vbus && Pt.BusPowered) {
        Pt.Starts++;
        Pt.PdFrom = S.Now + Pt.PdMs * 1000ull;
        Pt.TalkFrom = S.Now + Pt.TalkMs * 1000ull;
        Pt.GapFrom = S.Now + Pt.GapMs * 1000ull;
        Pt.GapTo = Pt.GapFrom + Pt.GapLenMs * 1000ull;
        Pt.ResetAt = Pt.PdFrom + 600000;
    }
    S.Vbus = on;
    Pt.Vbus = on;
}

static void SimLog(void *c, const char *f, ...)
{
    va_list a;
    (void)c;
    if (!S.Verbose)
        return;
    va_start(a, f);
    printf("  log: ");
    vprintf(f, a);
    printf("\n");
    va_end(a);
}

static const FUSB_OPS Ops = { NULL, SimRead, SimWrite, SimReadBurst, SimWriteBurst, SimDelay, SimNow, SimVbus, SimLog };

static void Fresh(int Type, int Cc1, upd_u32 ModeVdo)
{
    memset(&S, 0, sizeof(S));
    memset(&Pt, 0, sizeof(Pt));
    S.Reg[0x02] = 0x03;
    S.Reg[0x06] = 0x24;
    S.Verbose = getenv("V") != NULL;
    Pt.Type = Type;
    Pt.Cc1 = Cc1;
    Pt.Pd = 1;
    Pt.ModeVdo = ModeVdo;
    Pt.HpdHigh = 1;
    Pt.LastRxId = -1;
}

static int SentVdm(upd_u32 Hdr)
{
    for (int i = 0; i < Pt.NVdm; i++)
        if (Pt.Vdm[i] == Hdr)
            return 1;
    return 0;
}

/* A USB-C to DP adapter cable: captive plug, pins C and E (bits 15:8). */
#define MODE_ADAPTER   (UPD_DP_CAP_UFP_D | ((UPD_DP_PIN_C | UPD_DP_PIN_E) << 8))
/* A dock: receptacle, pins C and D (bits 23:16). */
#define MODE_DOCK      (UPD_DP_CAP_UFP_D | UPD_DP_CAP_RECEPTACLE | ((UPD_DP_PIN_C | UPD_DP_PIN_D) << 16))

static void TestHeaders(void)
{
    CHECK(UpdVdmHeader(UPD_SVID_DP, UPD_VDM_DP_STATUS, 1, UPD_VDM_REQ) == 0xFF018110u);
    CHECK(UpdVdmHeader(UPD_SVID_DP, UPD_VDM_DP_CONFIG, 1, UPD_VDM_REQ) == 0xFF018111u);
    CHECK(UpdVdmHeader(UPD_SVID_DP, UPD_VDM_ENTER_MODE, 1, UPD_VDM_REQ) == 0xFF018104u);
    CHECK(UpdVdmHeader(UPD_SVID_PD, UPD_VDM_DISC_IDENT, 0, UPD_VDM_REQ) == 0xFF008001u);
    CHECK(UpdVdmHeader(UPD_SVID_DP, UPD_VDM_DISC_MODES, 0, UPD_VDM_REQ) == 0xFF018003u);
    CHECK(UpdHeader(PD_DATA_SOURCE_CAP, 1, 0) == 0x1161);
    CHECK(UpdHeader(PD_CTRL_SOFT_RESET, 0, 0) == 0x016D);
    CHECK(UpdSourcePdo(1500) == 0x04019096u);
    CHECK(UpdHeaderRole(PD_DATA_REQUEST, 1, 0, 0, 0) == 0x1042);
    CHECK(UpdHeaderRole(PD_DATA_VENDOR_DEF, 1, 0, 0, 1) == 0x106F);
    CHECK(UpdHeaderRole(PD_DATA_SOURCE_CAP, 1, 0, 1, 1) == 0x1161);
    CHECK(UpdSinkRequest(0x0401912Cu) == 0x1200C832u);
    CHECK(UpdSinkRequest((100u << 10) | 10u) == 0x1200280Au);
    CHECK(UpdDpPickPin(MODE_ADAPTER, 0) == UPD_DP_PIN_C);
    CHECK(UpdDpPickPin(MODE_DOCK, 0) == UPD_DP_PIN_D);
    CHECK(UpdDpPickPin(MODE_DOCK, 1) == UPD_DP_PIN_C);
    CHECK(UpdDpPickPin(UPD_DP_CAP_UFP_D | (UPD_DP_PIN_D << 8), 1) == UPD_DP_PIN_D);
    CHECK(UpdDpConfigVdo(MODE_ADAPTER, UPD_DP_PIN_C) == 0x0402u);
}

static RK_PORT Port;

static void StartIdle(void)
{
    UDP_TYPEC_MAP boot;
    int t = Pt.Type;

    Pt.Type = T_OPEN;
    (void)UdpTypecMap(0, 2, &boot);
    RkPortInit(&Port, &Ops, 1500, 1, 0);
    RkPortSetPhyMap(&Port, &boot, 1);
    RkPortStart(&Port);
    CHECK(Port.State == RkPortIdle);
    CHECK(S.Vbus == 0);
    Pt.Type = t;
}

static upd_u32 PollUntilAttached(void)
{
    upd_u32 ev = 0;
    for (int i = 0; i < 5 && (Port.State == RkPortIdle); i++)
        ev |= RkPortPoll(&Port);
    return ev;
}

static upd_u32 Run(upd_u32 Ms);

static void TestHotplugAdapter(int Cc1)
{
    upd_u32 ev;

    Fresh(T_SINK, Cc1, MODE_ADAPTER);
    StartIdle();
    ev = PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp);
    CHECK(Port.Dp.DpLanes == 4 && Port.Dp.Pin == UPD_DP_PIN_C);
    CHECK(ev & RK_PORT_EV_MAP);
    CHECK(Port.Map.DpLanes == 4 && !Port.Map.Usb);
    CHECK(Port.Map.AuxInvert == (Cc1 ? 0u : 1u));
    CHECK(S.Vbus == 1 && Pt.Contract && Pt.Entered && Pt.Pin == UPD_DP_PIN_C);
    CHECK(SentVdm(0xFF018110u) && SentVdm(0xFF018111u) && SentVdm(0xFF018104u));
    CHECK(Port.Dp.Hpd == 1);
    RkPortPhyApplied(&Port);

    /* a monitor behind the adapter goes away and comes back */
    PartnerAttention(0, 0);
    ev = RkPortPoll(&Port);
    CHECK((ev & RK_PORT_EV_HPD) && Port.Dp.Hpd == 0);
    PartnerAttention(1, 1);
    ev = RkPortPoll(&Port);
    CHECK((ev & RK_PORT_EV_HPD) && (ev & RK_PORT_EV_IRQ_HPD) && Port.Dp.Hpd == 1);

    /* pulled */
    Pt.Type = T_OPEN;
    ev = RkPortPoll(&Port);
    CHECK(Port.State == RkPortSinkDp);      /* one open reading is not a detach */
    ev = RkPortPoll(&Port);
    CHECK(Port.State == RkPortIdle && (ev & RK_PORT_EV_DETACHED));
    CHECK(S.Vbus == 1);                     /* it got VBUS seconds ago: held for a moment */

    /* and back, the other way round */
    Pt.Type = T_SINK;
    Pt.Cc1 = !Cc1;
    PartnerPdReset();
    ev = PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp && (ev & RK_PORT_EV_MAP));
    CHECK(Port.Map.AuxInvert == (Cc1 ? 1u : 0u));
    CHECK(S.VbusCycles == 1);               /* the other way round: another plug */
    RkPortPhyApplied(&Port);

    /* pulled for good: 5 V off three seconds later; after a while, at once */
    Pt.Type = T_OPEN;
    Run(1000);
    CHECK(Port.State == RkPortIdle && S.Vbus == 1);
    Run(3000);
    CHECK(Port.State == RkPortIdle && S.Vbus == 0);
    Pt.Type = T_SINK;
    PartnerPdReset();
    Run(16000);
    CHECK(Port.State == RkPortSinkDp && S.Vbus == 1);
    Pt.Type = T_OPEN;
    Run(500);
    CHECK(Port.State == RkPortIdle && S.Vbus == 0);
}

static void TestDock(void)
{
    Fresh(T_SINK, 1, MODE_DOCK);
    Pt.Ra = 1;
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp);
    CHECK(Port.Dp.Pin == UPD_DP_PIN_D && Port.Dp.DpLanes == 2 && Port.Map.Usb);
    CHECK(Port.Dp.Vconn == 1);
    CHECK((S.Reg[0x02] & 0x20) != 0);       /* VCONN on CC2 */
    /* pin D normal is the boot mapping: no PHY work */
    CHECK(Port.PhyMapValid && Port.Map.DpLanes == Port.PhyMap.DpLanes);
}

static void TestUsbDisk(void)
{
    Fresh(T_SINK, 0, 0);
    Pt.Pd = 0;
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkUsb);
    CHECK(S.Vbus == 1 && S.VbusCycles == 0);
    CHECK(Port.Dp.CapsAcked == 0 && Port.Dp.CapsSent <= 6);
    CHECK(Port.Map.UsbRxPad == 2);          /* flipped USB3 */
    Pt.Type = T_OPEN;
    RkPortPoll(&Port);
    RkPortPoll(&Port);
    CHECK(Port.State == RkPortIdle);
    Run(3500);
    CHECK(S.Vbus == 0);
}

/* ---- the Nova's additions ---- */

static void SimPreMap(void *c, RK_PORT *p)
{
    (void)c;
    S.PreMaps++;
    S.PreMapVbus |= S.Vbus;
    RkPortPhyApplied(p);
}

static upd_u32 Run(upd_u32 Ms)
{
    upd_u64 end = S.Now + (upd_u64)Ms * 1000;
    upd_u32 ev = 0;

    while (S.Now < end) {
        S.Now += RkPortPollMs(&Port) * 1000;
        ev |= RkPortPoll(&Port);
    }
    return ev;
}

/* Either way round, a USB 3 device finds its lanes when it gets VBUS. */
static void TestPreMap(void)
{
    for (int cc1 = 0; cc1 < 2; cc1++) {
        Fresh(T_SINK, cc1, 0);
        Pt.Pd = 0;
        StartIdle();
        Port.PreMap = SimPreMap;
        (void)PollUntilAttached();
        CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1);
        CHECK(S.PreMaps == !cc1 && !S.PreMapVbus && S.VbusCycles == 0);
        CHECK(Port.PhyMap.UsbRxPad == (cc1 ? 0u : 2u));
        /* out and in the other way round, five times */
        for (int i = 0; i < 5; i++) {
            Pt.Type = T_OPEN;
            Run(i & 1 ? 1000 : 4500);
            CHECK(Port.State == RkPortIdle && S.Vbus == (i & 1));
            Pt.Type = T_SINK;
            Pt.Cc1 = !Pt.Cc1;
            Run(1500);
            CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1 && !S.PreMapVbus);
            CHECK(Port.PhyMap.UsbRxPad == (Pt.Cc1 ? 0u : 2u));
        }
        CHECK(Port.VbusFaults == 0);
    }
}

/* Found at the start with the firmware's VBUS on: only a wrong map cycles it. */
static void TestStartWithDevice(void)
{
    for (int cc1 = 0; cc1 < 2; cc1++) {
        UDP_TYPEC_MAP boot;

        Fresh(T_SINK, cc1, 0);
        Pt.Pd = 0;
        S.Vbus = Pt.Vbus = 1;
        (void)UdpTypecMap(0, 2, &boot);
        RkPortInit(&Port, &Ops, 1500, 1, 0);
        Port.PreMap = SimPreMap;
        RkPortSetPhyMap(&Port, &boot, 1);
        RkPortStart(&Port);
        CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1);
        CHECK(S.VbusCycles == !cc1 && S.PreMaps == !cc1 && !S.PreMapVbus);
        Run(20000);
        CHECK(S.VbusCycles == !cc1 && Port.State == RkPortSinkUsb);
    }
}

/* A monitor whose PD controller needs 3 s after VBUS. */
static void TestLateMonitor(void)
{
    upd_u32 ev;

    Fresh(T_SINK, 1, MODE_DOCK);
    StartIdle();
    Pt.PdFrom = S.Now + 4000000;
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkUsb);
    ev = Run(8000);
    CHECK(Port.State == RkPortSinkDp && Pt.Entered && (ev & RK_PORT_EV_CHANGED));
    CHECK(S.VbusCycles == 0);
}

/* A monitor that powers the port: Swaps 0 none, 1 it asks, 2 we ask. */
static void SourceMonitor(int Cc1, int Swaps, upd_u32 Slow)
{
    Fresh(T_OPEN, Cc1, MODE_DOCK);
    StartIdle();
    Port.PreMap = SimPreMap;
    S.Slow = Slow;
    Pt.Type = T_SOURCE;
    Pt.Drd = Swaps == 2;
    Pt.SwapsItself = Swaps == 1;
    Run(3000);
    CHECK(S.Vbus == 0 && S.BackFeed == 0);
    CHECK(Pt.Contract && Pt.Requests == 1);
    CHECK(S.PreMaps == !Cc1);
    if (!Swaps) {
        CHECK(Port.State == RkPortSource && !Pt.Entered && !RkPortDevice(&Port));
    } else {
        CHECK(Port.State == RkPortSinkDp && Pt.Entered && Pt.Ufp && RkPortDevice(&Port));
        CHECK(Port.Dp.DpLanes == 2 && Port.Map.AuxInvert == (Cc1 ? 0u : 1u));
        CHECK(Pt.OurDrSwaps == (Swaps == 2));
        PartnerAttention(0, 0);
        CHECK((Run(200) & RK_PORT_EV_HPD) && !Port.Dp.Hpd);
        PartnerAttention(1, 0);
        CHECK((Run(200) & RK_PORT_EV_HPD) && Port.Dp.Hpd);
        /* its Hard Reset: everything again, still no 5 V from us */
        PartnerPdReset();
        Pt.HardResets = 1;
        Pt.VbusAt = S.Now + 830000;
        Pt.CapsAt = Pt.VbusAt + 150000;
        S.IrqA |= 0x01;
        Run(4000);
        CHECK(Port.State == RkPortSinkDp && Pt.Entered && Pt.Requests == 2);
    }
    CHECK(Pt.SoftResets == 0);
    /* a partner's late Source_Capabilities are answered */
    {
        upd_u32 pdo = UPD_PDO_USB_COMM | (100u << 10) | 150u;
        int r = Pt.Requests;
        PSend(PD_DATA_SOURCE_CAP, &pdo, 1);
        Run(400);
        CHECK(Pt.Requests == r + 1 && Port.Dp.Contract);
    }
    Pt.Type = T_OPEN;
    Run(1000);
    CHECK(Port.State == RkPortIdle && S.Vbus == 0 && S.BackFeed == 0);
    /* then an ordinary device: our VBUS again */
    Pt.Type = T_SINK;
    Pt.Pd = 0;
    Run(1500);
    CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1 && S.BackFeed == 0);
}

/* A contract from before this driver started: Soft_Reset finds it. */
static void TestSourceAlreadyContracted(void)
{
    Fresh(T_SOURCE, 1, MODE_DOCK);
    Pt.Drd = 1;
    Pt.SrcVbus = 1;
    Pt.Contract = 1;
    Pt.RdSince = 1;
    RkPortInit(&Port, &Ops, 1500, 1, 0);
    RkPortStart(&Port);
    CHECK(Pt.SoftResets == 1 && Pt.HardResets == 0);
    CHECK(Port.State == RkPortSinkDp && S.BackFeed == 0);
}

/* A legacy A-to-C cable to a PC or charger: no PD at all. */
static void TestLegacySource(void)
{
    Fresh(T_OPEN, 0, 0);
    StartIdle();
    Pt.Type = T_SOURCE;
    Pt.Pd = 0;
    Run(6000);
    CHECK(Port.State == RkPortSource && !RkPortDevice(&Port) && S.Vbus == 0);
    CHECK(Pt.HardResets <= 1 && S.BackFeed == 0);
    Run(20000);
    CHECK(Port.State == RkPortSource && Pt.HardResets <= 1 && S.Vbus == 0);
    Pt.Type = T_OPEN;
    Run(1000);
    CHECK(Port.State == RkPortIdle);
}

/* A dual-role partner (a dock, a phone) ends up as our sink. */
static void TestDualRole(void)
{
    for (int k = 0; k < 12; k++) {
        Fresh(T_OPEN, k & 1, MODE_DOCK);
        StartIdle();
        S.Now += (upd_u64)k * 13000;
        Pt.Type = T_SOURCE;
        Pt.Drp = 1;
        Run(3000);
        CHECK(Port.State == RkPortSinkDp && S.Vbus == 1 && S.BackFeed == 0 && !Port.Dp.PowerSink);
    }
}

static void TestVbusFault(void)
{
    Fresh(T_SINK, 1, 0);
    Pt.Pd = 0;
    StartIdle();
    (void)PollUntilAttached();
    Run(1000);
    CHECK(Port.State == RkPortSinkUsb && Port.VbusSeen);
    S.Shorted = 1;
    CHECK(Run(1000) & RK_PORT_EV_DETACHED);
    CHECK(Port.State == RkPortFault && S.Vbus == 0 && Port.VbusFaults == 1);
    Run(10000);
    CHECK(Port.State == RkPortFault && S.Vbus == 0);    /* off until unplugged */
    S.Shorted = 0;
    Pt.Type = T_OPEN;
    Run(1000);
    CHECK(Port.State == RkPortIdle);
    Pt.Type = T_SINK;
    Run(1000);
    CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1);

    /* 5 V on the connector already, from elsewhere: ours stays off */
    Fresh(T_SINK, 1, 0);
    Pt.Pd = 0;
    StartIdle();
    Pt.ExtVbus = 1;
    Run(5000);
    CHECK(Port.State == RkPortFault && S.Vbus == 0 && S.BackFeed == 0 && Port.VbusFaults == 1);
}

/* A partner that sends Hard Reset for ever is left alone. */
static void TestHardResetLoop(void)
{
    Fresh(T_SINK, 1, MODE_DOCK);
    StartIdle();
    (void)PollUntilAttached();
    for (int i = 0; i < 6; i++) {
        PartnerPdReset();
        S.IrqA |= 0x01;
        Run(300);
    }
    CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1 && Port.HardResets == 3);
    Pt.Type = T_OPEN;
    Run(4500);
    CHECK(Port.State == RkPortIdle && S.Vbus == 0);
}

/* Transfers through UEFI are slower than on a bus of our own. */
static void TestSlowTransport(void)
{
    Fresh(T_SINK, 0, MODE_ADAPTER);
    S.Slow = 1000;
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp && Pt.Contract && Pt.Entered);
}

/* No sink role: the TaishanPi 4M's behaviour. */
static void TestCharger(void)
{
    Fresh(T_SOURCE, 1, 0);
    StartIdle();
    /* a source pulls no line low in watch mode: found at the start only */
    RkPortInit(&Port, &Ops, 1500, 1, 0);
    Port.SinkRole = 0;
    RkPortStart(&Port);
    CHECK(Port.State == RkPortSource && S.Vbus == 0);
    Pt.Type = T_OPEN;
    RkPortPoll(&Port);
    RkPortPoll(&Port);
    CHECK(Port.State == RkPortIdle);
}

/* The firmware entered the mode at boot and left the session running. */
static void FirmwareLeftDp(int IgnoreSoftReset)
{
    UDP_TYPEC_MAP m;

    Fresh(T_SINK, 1, MODE_ADAPTER);
    Pt.IgnoreSoftReset = IgnoreSoftReset;
    S.Vbus = Pt.Vbus = 1;
    Pt.Contract = Pt.Entered = 1;
    Pt.Pin = UPD_DP_PIN_C;
    Pt.LastRxId = 0;                        /* our next MessageID 0 would be a "retry" */
    Pt.TxId = 5;
    S.Reg[0x02] = 0x40 | 0x04;              /* PU_EN1, MEAS_CC1 */
    S.Reg[0x03] = 0x80 | 0x20 | 0x10 | 0x04 | 0x01;
    S.Reg[0x04] = 0x26;
    (void)UdpTypecMap(0, 4, &m);
    RkPortInit(&Port, &Ops, 1500, 1, 0);
    RkPortSetPhyMap(&Port, &m, 1);
}

static void TestAdopt(void)
{
    upd_u32 ev;

    FirmwareLeftDp(0);
    ev = RkPortStart(&Port);
    CHECK(Port.State == RkPortSinkDp && Port.Dp.Adopted);
    CHECK(Pt.SoftResets == 1 && Pt.HardResets == 0 && S.VbusCycles == 0);
    CHECK(Pt.Contract);
    CHECK(!SentVdm(0xFF018104u));           /* no Enter Mode */
    CHECK(!SentVdm(0xFF018111u));           /* no Configure: the PHY has 4 lanes */
    CHECK(SentVdm(0xFF018110u));
    CHECK(!(ev & RK_PORT_EV_MAP));
    CHECK(Port.Adoptions == 1);
}

/* An I2C bus that fails for a while says nothing about the plug. */
static void TestI2cOutage(int Type, upd_u32 Mode, int SinkRole, RK_PORT_STATE State)
{
    int cycles, vbus;

    Fresh(Type, 1, Mode);
    Pt.Pd = Mode != 0;
    if (Type == T_SOURCE) {
        RkPortInit(&Port, &Ops, 1500, 1, 0);
        Port.SinkRole = SinkRole;
        RkPortStart(&Port);
    } else {
        StartIdle();
        (void)PollUntilAttached();
    }
    Run(1000);
    CHECK(Port.State == State);
    cycles = S.VbusCycles;
    vbus = S.Vbus;

    S.I2cDead = 1;
    CHECK(!(Run(5000) & RK_PORT_EV_DETACHED));
    CHECK(Port.State == State && S.VbusCycles == cycles && S.Vbus == vbus);
    S.I2cDead = 0;
    CHECK(!(Run(5000) & RK_PORT_EV_DETACHED));
    CHECK(Port.State == State && S.VbusCycles == cycles && S.Vbus == vbus);

    /* one open reading, a failure, one more: still a detach */
    Pt.Type = T_OPEN;
    RkPortPoll(&Port);
    CHECK(Port.State == State);
    S.I2cDead = 1;
    RkPortPoll(&Port);
    CHECK(Port.State == State);
    S.I2cDead = 0;
    RkPortPoll(&Port);
    CHECK(Port.State == RkPortIdle);
}

/* One read that fails while a device is being attached, whichever it is, is
 * not someone else's 5 V on the connector: no fault state, which only pulling
 * the plug ends, and the device is attached a moment later. */
static void TestAttachOneBadRead(void)
{
    int reads, k;

    Fresh(T_SINK, 0, 0);
    Pt.Pd = 0;
    StartIdle();
    S.Reads = 0;
    (void)PollUntilAttached();
    reads = S.Reads;
    CHECK(Port.State == RkPortSinkUsb && reads > 0);

    for (k = 1; k <= reads; k++) {
        Fresh(T_SINK, 0, 0);
        Pt.Pd = 0;
        StartIdle();
        S.FailRead = k;
        (void)PollUntilAttached();
        Run(3000);
        if (Port.State != RkPortSinkUsb || Port.VbusFaults != 0 || S.Vbus != 1)
            printf("  read %d of %d failed: state %d, faults %u, VBUS %d\n", k, reads, (int)Port.State,
                   (unsigned)Port.VbusFaults, S.Vbus);
        CHECK(Port.VbusFaults == 0);
        CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1);
    }
}

static void TestAdoptNoSoftReset(void)
{
    FirmwareLeftDp(1);
    (void)RkPortStart(&Port);
    /* its power stays, and the mode it is still in with it */
    CHECK(Pt.HardResets == 0 && S.VbusCycles == 0 && Pt.Contract);
    CHECK(Port.State == RkPortSinkDp && Port.Dp.Adopted);
}

static void TestPartnerSoftAndHardReset(void)
{
    upd_u32 o = 0;

    Fresh(T_SINK, 1, MODE_ADAPTER);
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp);
    RkPortPhyApplied(&Port);

    /* the sink's Soft_Reset: Accept, then our caps and a new contract */
    Pt.Contract = 0;
    Pt.TxId = 0;
    RxMsg((upd_u16)(PD_CTRL_SOFT_RESET | (1u << 6)), NULL, 0);
    Pt.TxId = 1;
    int caps = Pt.Caps;
    (void)RkPortPoll(&Port);
    CHECK(Pt.Caps == caps + 1 && Pt.Contract && Port.State == RkPortSinkDp);

    /* a Hard Reset from the sink: everything again, with its power on */
    S.IrqA |= 0x01;
    PartnerPdReset();
    (void)RkPortPoll(&Port);
    CHECK(Port.HardResets == 1 && S.VbusCycles == 0);
    CHECK(Port.State == RkPortSinkDp && Pt.Entered);
    (void)o;
}

static void TestNoChip(void)
{
    Fresh(-1, 1, 0);
    RkPortInit(&Port, &Ops, 1500, 1, 0);
    RkPortStart(&Port);
    CHECK(Port.State == RkPortOff);
}

/* A FIFO that never reads empty: the worker still gets its turn back, and
 * still sees the plug go. */
static void TestStuckFifo(void)
{
    upd_u64 t0;

    Fresh(T_SINK, 1, MODE_ADAPTER);
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp);
    S.Stuck = 1;
    t0 = S.Now;
    for (int i = 0; i < 20; i++)
        (void)RkPortPoll(&Port);
    CHECK(S.Now - t0 < 20000000u);          /* no poll takes a second */
    CHECK(Port.State == RkPortSinkDp && S.VbusCycles == 0);
    Pt.Type = T_OPEN;
    RkPortPoll(&Port);
    RkPortPoll(&Port);
    CHECK(Port.State == RkPortIdle);
}

/* ---- the PHY against fake registers ---- */

typedef struct {
    unsigned int R[UDPHY_BLOCKS][0x2000];
    int PmaInResetAccess;
} FAKEPHY;

static FAKEPHY F;

static unsigned int FRd(void *c, int b, unsigned int off)
{
    (void)c;
    if (b == UDPHY_PMA && (F.R[UDPHY_CRU][0xB20 / 4] & 4))
        F.PmaInResetAccess++;
    if (b == UDPHY_PMA && off == 0x350)
        return 0xC0;    /* LCPLL locked */
    return F.R[b][off / 4];
}

static void FWr(void *c, int b, unsigned int off, unsigned int v)
{
    (void)c;
    if (b == UDPHY_PMA) {
        if (F.R[UDPHY_CRU][0xB20 / 4] & 4)
            F.PmaInResetAccess++;
        F.R[b][off / 4] = v;
    } else {
        /* hiword mask */
        unsigned int m = v >> 16;
        F.R[b][off / 4] = (F.R[b][off / 4] & ~m) | (v & m);
    }
}

static void FDelay(void *c, unsigned int us) { (void)c; (void)us; }

static const UDPHY_OPS POps = { NULL, FRd, FWr, FDelay };

static void TestPhy(void)
{
    UDP_TYPEC_MAP m, r;
    int dp;

    memset(&F, 0, sizeof(F));
    F.R[UDPHY_CRU][0xB20 / 4] = 4;          /* PMA in reset */
    CHECK(!UdphyPmaAccessible(&POps));
    CHECK(!UdphyReadMap(&POps, &r, &dp));
    CHECK(F.PmaInResetAccess == 0);

    /* pin C, normal: all four pads DP, USB3 off */
    (void)UdpTypecMap(0, 4, &m);
    CHECK(UdphyApply(&POps, &m, 1, 1) == 0);
    CHECK(F.PmaInResetAccess == 0);
    CHECK((F.R[UDPHY_PMA][0x288 / 4] & 0xFF) == 0xFF);
    CHECK((F.R[UDPHY_VOGRF][0] & 0x3FF) == 0x04B);
    CHECK((F.R[UDPHY_USBGRF][0x1c / 4] & 0xFFFF) == 0x1189);
    CHECK(F.R[UDPHY_PMA][0x38C / 4] & 8);
    CHECK(UdphyReadMap(&POps, &r, &dp) && dp && r.DpLanes == 4 && !r.AuxInvert);

    /* pin D, flipped: DP on pads 0/1, USB3 on 2/3 and enabled */
    (void)UdpTypecMap(1, 2, &m);
    CHECK(UdphyApply(&POps, &m, 1, 1) == 0);
    CHECK((F.R[UDPHY_PMA][0x288 / 4] & 0xFF) == 0x33);
    CHECK((F.R[UDPHY_VOGRF][0] & 0x3FF) == 0x304);
    CHECK((F.R[UDPHY_USBGRF][0x1c / 4] & 0xFFFF) == 0x1100);
    CHECK(UdphyReadMap(&POps, &r, &dp) && dp && r.DpLanes == 2 && r.AuxInvert && r.Usb);
    CHECK(UdphyUsb3Enabled(&POps));

    /* USB3 not allowed (setup option off): u3 port stays disabled */
    CHECK(UdphyApply(&POps, &m, 0, 0) == 0);
    CHECK((F.R[UDPHY_USBGRF][0x1c / 4] & 0xFFFF) == 0x1189);
    CHECK((F.R[UDPHY_PMA][0x288 / 4] & 0x0F) == 0);
    CHECK(!UdphyUsb3Enabled(&POps));
    F.R[UDPHY_USBGRF][0x1c / 4] = 0x0188;   /* firmware that writes mainline's value */
    CHECK(!UdphyUsb3Enabled(&POps));

    /* DP on a PHY that has the mapping already: lanes only, no reset */
    F.R[UDPHY_CRU][0xA08 / 4] = 0;
    CHECK(UdphyDpPower(&POps, &m) == 0);
    CHECK((F.R[UDPHY_PMA][0x288 / 4] & 0xFF) == 0x33);
    CHECK((F.R[UDPHY_CRU][0xA08 / 4] & 0xF00) == 0);
    F.R[UDPHY_CRU][0xB20 / 4] = 4;
    CHECK(UdphyDpPower(&POps, &m) == -1);
    F.R[UDPHY_CRU][0xB20 / 4] = 0;

    UdphySetHpd(&POps, UDPHY_HPD_HIGH);
    CHECK((F.R[UDPHY_VOGRF][0] & 0xC00) == 0xC00);
    UdphySetHpd(&POps, UDPHY_HPD_LOW);
    CHECK((F.R[UDPHY_VOGRF][0] & 0xC00) == 0x400);
    UdphySetHpd(&POps, UDPHY_HPD_RELEASED);
    CHECK((F.R[UDPHY_VOGRF][0] & 0xC00) == 0);
}

/* The PHY was busy while the device got VBUS: power off and on once the lanes are right. */
static void TestLateMap(void)
{
    Fresh(T_SINK, 0, 0);
    Pt.Pd = 0;
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkUsb && S.Vbus == 1 && S.VbusCycles == 0);
    RkPortPhyApplied(&Port);
    CHECK(RkPortCycleVbus(&Port) == 1 && S.Vbus == 1 && S.VbusCycles == 1);
    Run(20000);
    CHECK(Port.State == RkPortSinkUsb && S.VbusCycles == 1 && Port.VbusFaults == 0);
    Pt.Type = T_OPEN;
    Run(4500);
    CHECK(Port.State == RkPortIdle && RkPortCycleVbus(&Port) == 0 && S.Vbus == 0);
    /* a DisplayPort session keeps its power */
    Fresh(T_SINK, 1, MODE_ADAPTER);
    StartIdle();
    (void)PollUntilAttached();
    CHECK(Port.State == RkPortSinkDp && RkPortCycleVbus(&Port) == 0 && S.VbusCycles == 0);
}

/*
 * The FHD monitor: it lives on our VBUS, answers PD after a second or
 * more and lets go of CC on the way. Whatever its timing, it is started
 * once and its power is never taken away.
 */
static void BusMonitor(upd_u32 Pd, upd_u32 Talk, upd_u32 Gap, upd_u32 GapLen, int Impatient)
{
    Pt.BusPowered = 1;
    Pt.PdMs = Pd;
    Pt.TalkMs = Talk;
    Pt.GapMs = Gap;
    Pt.GapLenMs = GapLen;
    Pt.Impatient = Impatient;
}

static void TestBusPowered(void)
{
    static const upd_u32 pd[] = { 100, 900, 2000, 4000 }, gap[] = { 300, 1000, 2500, 5000 };
    int n = 0;

    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            for (int len = 0; len < 3; len++)
                for (int imp = 0; imp < 2; imp++)
                    for (int slow = 0; slow < 2; slow++) {
                        Fresh(T_SINK, i & 1, MODE_DOCK);
                        S.Slow = slow ? 120 : 0;
                        StartIdle();
                        BusMonitor(pd[i], pd[i] + (j & 1) * 1500, gap[j], len * 900, imp);
                        Run(16000);
                        CHECK(Port.State == RkPortSinkDp && Pt.Entered && S.Vbus == 1);
                        CHECK(Pt.Starts == 1 && S.VbusCycles == 0);
                        n++;
                    }
    /* Found by the firmware but never spoken to: Windows starts while it does */
    for (int i = 0; i < 4; i++) {
        UDP_TYPEC_MAP m;

        FirmwareLeftDp(0);
        S.Vbus = Pt.Vbus = 0;
        PartnerPdReset();
        BusMonitor(pd[i], pd[i] + 1000, 700, 900, i & 1);
        SimVbus(NULL, 1);
        (void)UdpTypecMap(0, 2, &m);
        RkPortSetPhyMap(&Port, &m, 1);
        (void)RkPortStart(&Port);
        Run(16000);
        CHECK(Port.State == RkPortSinkDp && Pt.Starts == 1 && S.VbusCycles == 0);
    }
    /* one with power of its own that gave up on PD: one cycle, not more */
    Fresh(T_SINK, 1, MODE_DOCK);
    StartIdle();
    Pt.TalkFrom = ~0ull;
    Run(30000);
    CHECK(Port.State == RkPortSinkUsb && S.VbusCycles == 1 && Port.VbusCuts == 1);
    /* a USB disk the firmware offered PD to: in use, never switched off */
    FirmwareLeftDp(0);
    Pt.Pd = 0;
    (void)RkPortStart(&Port);
    Run(30000);
    CHECK(Port.State == RkPortSinkUsb && S.VbusCycles == 0 && Pt.HardResets == 0);
    if (S.Verbose)
        printf("%d monitors\n", n);
}

/*
 * A monitor left deaf by a restart: Rd and VBUS there, no PD answer ever
 * until its power goes off and on. UsbAt: when a USB device shows, 0 never.
 */
static int UsbNow = -1;
static upd_u64 UsbFrom, UsbTo;
static int SimUsbDevice(void *c, RK_PORT *p)
{
    (void)c; (void)p;
    if (UsbNow < 0)
        return -1;
    return S.Now >= UsbFrom && S.Now < UsbTo;
}

static void DeafAtStart(int Usb, upd_u64 From, upd_u64 To, int Adopt, upd_u32 Pd, upd_u32 Gap)
{
    UDP_TYPEC_MAP m;

    FirmwareLeftDp(0);
    PartnerPdReset();
    BusMonitor(Pd, Pd + 1000, Gap, 900, 0);
    Pt.PdFrom = Pt.TalkFrom = ~0ull;
    if (!Adopt)
        S.Reg[0x02] = S.Reg[0x03] = 0;      /* an idle chip, VBUS on */
    (void)UdpTypecMap(0, 2, &m);
    RkPortSetPhyMap(&Port, &m, 1);
    Port.UsbDevice = SimUsbDevice;
    UsbNow = Usb;
    UsbFrom = From * 1000;
    UsbTo = To * 1000;
    (void)RkPortStart(&Port);
}

static void TestDeafMonitor(void)
{
    static const upd_u32 pd[] = { 100, 900, 2000, 4000 };

    for (int adopt = 0; adopt < 2; adopt++)
        for (int i = 0; i < 4; i++)
            for (int gap = 0; gap < 2; gap++) {
                DeafAtStart(0, ~0ull / 1000, ~0ull / 1000, adopt, pd[i], gap ? 1000 : 300);
                CHECK(Port.State == RkPortSinkUsb && Port.AtStart);
                Run(3000);
                CHECK(S.VbusCycles == 0);
                Run(27000);
                CHECK(Port.State == RkPortSinkDp && Pt.Entered && S.Vbus == 1);
                CHECK(S.VbusCycles == 1 && Port.SilentCuts == 1 && Pt.Starts == 1);
            }
    /* still deaf after it: once is all */
    DeafAtStart(0, ~0ull / 1000, ~0ull / 1000, 1, 100, 300);
    Pt.BusPowered = 0;
    Run(90000);
    CHECK(Port.State == RkPortSinkUsb && S.VbusCycles == 1 && S.Vbus == 1);
    /* a USB device there all along, one that came late, one that went to sleep */
    DeafAtStart(0, 0, ~0ull / 1000, 1, 100, 300);
    Run(60000);
    CHECK(S.VbusCycles == 0 && Port.UsbSeen);
    DeafAtStart(0, 4000, ~0ull / 1000, 1, 100, 300);
    Run(60000);
    CHECK(S.VbusCycles == 0 && Port.UsbSeen);
    DeafAtStart(0, 1000, 2000, 1, 100, 300);
    Run(60000);
    CHECK(S.VbusCycles == 0 && Port.UsbSeen);
    /* the controller cannot be read */
    DeafAtStart(-1, 0, 0, 1, 100, 300);
    Run(60000);
    CHECK(S.VbusCycles == 0 && Port.State == RkPortSinkUsb);
    /* the same silence from something plugged in later: a lamp, a fan */
    Fresh(T_SINK, 1, 0);
    Pt.Pd = 0;
    StartIdle();
    Port.UsbDevice = SimUsbDevice;
    UsbNow = 0;
    UsbFrom = UsbTo = 0;
    Run(60000);
    CHECK(S.VbusCycles == 0 && Port.State == RkPortSinkUsb);
}

int main(void)
{
    TestHeaders();
    TestHotplugAdapter(1);
    TestHotplugAdapter(0);
    TestDock();
    TestUsbDisk();
    TestCharger();
    TestAttachOneBadRead();
    TestI2cOutage(T_SINK, 0, 1, RkPortSinkUsb);
    TestI2cOutage(T_SINK, MODE_ADAPTER, 1, RkPortSinkDp);
    TestI2cOutage(T_SOURCE, 0, 0, RkPortSource);
    TestI2cOutage(T_SOURCE, 0, 1, RkPortSource);
    TestAdopt();
    TestAdoptNoSoftReset();
    TestPartnerSoftAndHardReset();
    TestNoChip();
    TestStuckFifo();
    TestPreMap();
    TestLateMap();
    TestStartWithDevice();
    TestLateMonitor();
    for (int cc1 = 0; cc1 < 2; cc1++)
        for (int swaps = 0; swaps < 3; swaps++) {
            SourceMonitor(cc1, swaps, 0);
            SourceMonitor(cc1, swaps, 1000);
        }
    TestSourceAlreadyContracted();
    TestLegacySource();
    TestDualRole();
    TestVbusFault();
    TestHardResetLoop();
    TestBusPowered();
    TestDeafMonitor();
    TestSlowTransport();
    TestPhy();
    if (fails) {
        printf("%d check(s) failed\n", fails);
        return 1;
    }
    printf("novausbcpd port engine: all checks passed\n");
    return 0;
}
