/*++

Module Name:

    hw.c

Abstract:

    Rockchip SPI transfer engine (full-duplex). Verified against the kernel
    driver drivers/spi/spi-rockchip.c.

    Every transfer runs in TR (transmit & receive) mode: each clocked frame
    sends one byte and receives one. Read = clock zeros and keep RX; Write =
    send TX and drop RX; full-duplex = both. CS is asserted via SER for the
    whole transfer and released at the end.

    A transfer that takes long enough (the 64-byte gamepad frame is ~370 us at
    1.4 MHz) fills the TX FIFO, unmasks the RX-threshold interrupt and sleeps
    on an event the DPC sets, the same way spi-rockchip.c runs PIO transfers.
    Short transfers, or calls above APC_LEVEL, are polled as before.

Environment:

    Kernel mode. Transfers at PASSIVE_LEVEL (polled at any IRQL).

--*/

#include "rk3xspi.h"

_Use_decl_annotations_
ULONG
Rk3xSpiComputeBaudr(
    ULONG InputClockHz,
    ULONG TargetHz
    )
{
    ULONG baudr;

    if (TargetHz == 0) {
        TargetHz = RK3XSPI_DEFAULT_HZ;
    }

    //
    // sclk = input / BAUDR; round the divider up (so we never exceed the
    // requested rate) and to the next even value (BAUDR must be even).
    //
    baudr = (InputClockHz + TargetHz - 1) / TargetHz;
    if (baudr < RKSPI_BAUDR_MIN) {
        baudr = RKSPI_BAUDR_MIN;
    }
    baudr = (baudr + 1) & ~1u;
    if (baudr > RKSPI_BAUDR_MAX) {
        baudr = RKSPI_BAUDR_MAX;
    }
    return baudr;
}

_Use_decl_annotations_
VOID
Rk3xSpiHwInit(
    PRK3XSPI_CONTEXT Ctx
    )
{
    RkSpiWrite(Ctx->Regs, RKSPI_SSIENR, 0);   // disabled until a transfer
    RkSpiWrite(Ctx->Regs, RKSPI_IMR, 0);      // masked until a transfer waits
    RkSpiWrite(Ctx->Regs, RKSPI_ICR, RKSPI_ICR_ALL);
    RkSpiWrite(Ctx->Regs, RKSPI_DMACR, 0);    // no DMA

    Ctx->Version = RkSpiRead(Ctx->Regs, RKSPI_VERSION);
    Ctx->FifoLen = (Ctx->Version == RKSPI_VER2_TYPE1 || Ctx->Version == RKSPI_VER2_TYPE2) ?
                   RKSPI_FIFO_DEPTH_V2 : RKSPI_FIFO_DEPTH;
}

_Use_decl_annotations_
BOOLEAN
Rk3xSpiEvtInterruptIsr(
    WDFINTERRUPT Interrupt,
    ULONG MessageID
    )
{
    PRK3XSPI_CONTEXT ctx = GetControllerContext(WdfInterruptGetDevice(Interrupt));

    UNREFERENCED_PARAMETER(MessageID);

    if (ctx->Regs == NULL ||
        (RkSpiRead(ctx->Regs, RKSPI_ISR) & RKSPI_INT_MASK) == 0) {
        return FALSE;
    }

    //
    // RF_FULL is a level condition: mask it here so the line drops; the
    // waiting thread drains the FIFO and unmasks it again if needed.
    //
    RkSpiWrite(ctx->Regs, RKSPI_IMR, 0);
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

_Use_decl_annotations_
VOID
Rk3xSpiEvtInterruptDpc(
    WDFINTERRUPT Interrupt,
    WDFOBJECT AssociatedObject
    )
{
    PRK3XSPI_CONTEXT ctx = GetControllerContext(WdfInterruptGetDevice(Interrupt));

    UNREFERENCED_PARAMETER(AssociatedObject);

    KeSetEvent(&ctx->XferEvent, IO_NO_INCREMENT, FALSE);
}

static
BOOLEAN
Rk3xSpiTimedOut(
    _In_ LARGE_INTEGER Start,
    _In_ LARGE_INTEGER Freq,
    _In_ LONGLONG LimitUs
    )
{
    LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
    return ((now.QuadPart - Start.QuadPart) * 1000000LL / Freq.QuadPart) > LimitUs;
}

static
NTSTATUS
Rk3xSpiWaitIdle(
    _In_ volatile UCHAR *Regs,
    _In_ LARGE_INTEGER Start,
    _In_ LARGE_INTEGER Freq,
    _In_ LONGLONG LimitUs
    )
{
    while (RkSpiRead(Regs, RKSPI_SR) & RKSPI_SR_BUSY) {
        if (Rk3xSpiTimedOut(Start, Freq, LimitUs)) {
            return STATUS_IO_TIMEOUT;
        }
    }
    return STATUS_SUCCESS;
}

//
// One chunk, spinning on SR (the original engine). With Sleep the thread
// gives the processor away for a millisecond whenever the FIFO has nothing
// for it: for clocks so slow that spinning would take seconds.
//
static
NTSTATUS
Rk3xSpiChunkPolled(
    _In_ PRK3XSPI_CONTEXT Ctx,
    _In_reads_bytes_opt_(Chunk) PUCHAR Tx,
    _Out_writes_bytes_opt_(Chunk) PUCHAR Rx,
    _In_ ULONG Chunk,
    _In_ LARGE_INTEGER Start,
    _In_ LARGE_INTEGER Freq,
    _In_ LONGLONG LimitUs,
    _In_ BOOLEAN Sleep
    )
{
    volatile UCHAR *regs = Ctx->Regs;
    ULONG txi = 0;
    ULONG rxi = 0;

    while (rxi < Chunk) {
        ULONG sr;

        //
        // Push TX while the FIFO has room and we stay <= FIFO_DEPTH ahead of
        // RX (each TX frame produces an RX frame; keeping the gap bounded
        // prevents RX overflow).
        //
        while (txi < Chunk &&
               (txi - rxi) < Ctx->FifoLen &&
               !(RkSpiRead(regs, RKSPI_SR) & RKSPI_SR_TF_FULL)) {
            RkSpiWriteData(regs, (Tx != NULL) ? Tx[txi] : 0);
            txi += 1;
        }

        //
        // Drain whatever RX is available.
        //
        sr = RkSpiRead(regs, RKSPI_SR);
        while (rxi < Chunk && !(sr & RKSPI_SR_RF_EMPTY)) {
            ULONG v = RkSpiReadData(regs);
            if (Rx != NULL) {
                Rx[rxi] = (UCHAR)v;
            }
            rxi += 1;
            sr = RkSpiRead(regs, RKSPI_SR);
        }

        if (Rk3xSpiTimedOut(Start, Freq, LimitUs)) {
            return STATUS_IO_TIMEOUT;
        }

        if (Sleep && rxi < Chunk) {
            LARGE_INTEGER wait;

            wait.QuadPart = -10000;       // 1 ms
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &wait);
        }
    }

    return Rk3xSpiWaitIdle(regs, Start, Freq, LimitUs);
}

//
// One chunk, sleeping on the RX-threshold interrupt. The controller is
// enabled with CTRLR1 and RXFTLR (= Ftl - 1) already set, CS not yet asserted.
//
// RXFTLR cannot change while the controller is enabled, so -- as in
// spi-rockchip.c -- the reader leaves Ftl words in the FIFO near the end:
// the last interrupt then fires exactly when the final word arrives.
//
static
NTSTATUS
Rk3xSpiChunkIrq(
    _In_ PRK3XSPI_CONTEXT Ctx,
    _In_ PRK3XSPI_TARGET Target,
    _In_reads_bytes_opt_(Chunk) PUCHAR Tx,
    _Out_writes_bytes_opt_(Chunk) PUCHAR Rx,
    _In_ ULONG Chunk,
    _In_ ULONG Ftl,
    _In_ LARGE_INTEGER Start,
    _In_ LARGE_INTEGER Freq,
    _In_ LONGLONG LimitUs
    )
{
    volatile UCHAR *regs = Ctx->Regs;
    ULONG txi = 0;
    ULONG rxi = 0;
    LARGE_INTEGER wait;

    wait.QuadPart = -(LONGLONG)RK3XSPI_IRQ_WAIT_MS * 10000;

    //
    // Fill the TX FIFO, then assert CS (which starts the clock).
    //
    while (txi < Chunk && txi < Ctx->FifoLen) {
        RkSpiWriteData(regs, (Tx != NULL) ? Tx[txi] : 0);
        txi += 1;
    }
    RkSpiWrite(regs, RKSPI_SER, RKSPI_SER_CS(Target->ChipSelect));

    while (rxi < Chunk) {
        ULONG rxLeft = Chunk - rxi;
        ULONG words;
        ULONG keep;

        KeClearEvent(&Ctx->XferEvent);
        RkSpiWrite(regs, RKSPI_IMR, RKSPI_INT_RF_FULL);
        (VOID)KeWaitForSingleObject(&Ctx->XferEvent, Executive, KernelMode, FALSE, &wait);
        RkSpiWrite(regs, RKSPI_IMR, 0);   // the ISR did too, unless it timed out

        //
        // Reader: take what is there, but leave Ftl words while more are due.
        //
        words = RkSpiRead(regs, RKSPI_RXFLR);
        if (words > rxLeft) {
            words = rxLeft;
        }
        keep = rxLeft - words;
        if (keep != 0 && keep < Ftl) {
            words = rxLeft - Ftl;
        }
        for (; words != 0; words -= 1) {
            ULONG v = RkSpiReadData(regs);
            if (Rx != NULL) {
                Rx[rxi] = (UCHAR)v;
            }
            rxi += 1;
        }

        //
        // Writer: top the TX FIFO up. TX in flight never exceeds the FIFO
        // depth beyond what RX has drained, so RX cannot overflow.
        //
        if (txi < Chunk) {
            ULONG txFree = Ctx->FifoLen - RkSpiRead(regs, RKSPI_TXFLR);
            ULONG outstanding = txi - rxi;
            if (outstanding >= Ctx->FifoLen) {
                txFree = 0;
            } else if (txFree > Ctx->FifoLen - outstanding) {
                txFree = Ctx->FifoLen - outstanding;
            }
            while (txi < Chunk && txFree != 0) {
                RkSpiWriteData(regs, (Tx != NULL) ? Tx[txi] : 0);
                txi += 1;
                txFree -= 1;
            }
        }

        if (rxi < Chunk && Rk3xSpiTimedOut(Start, Freq, LimitUs)) {
            return STATUS_IO_TIMEOUT;
        }
    }

    return Rk3xSpiWaitIdle(regs, Start, Freq, LimitUs);
}

_Use_decl_annotations_
NTSTATUS
Rk3xSpiTransfer(
    PRK3XSPI_CONTEXT Ctx,
    PRK3XSPI_TARGET Target,
    PUCHAR Tx,
    PUCHAR Rx,
    ULONG Length
    )
{
    volatile UCHAR *regs = Ctx->Regs;
    NTSTATUS status = STATUS_SUCCESS;
    LARGE_INTEGER start;
    LARGE_INTEGER freq;
    ULONG cr0;
    ULONG done = 0;
    ULONGLONG expectedUs;
    LONGLONG limitUs;
    BOOLEAN useIrq;
    BOOLEAN sleep;

    if (Length == 0) {
        return STATUS_SUCCESS;
    }

    //
    // Wire time: Length * 8 bits at (input / BAUDR) Hz.
    //
    expectedUs = (ULONGLONG)Length * 8 * Target->Baudr / (RK3XSPI_INPUT_CLK_HZ / 1000000);
    useIrq = Ctx->Interrupt != NULL &&
             expectedUs >= RK3XSPI_IRQ_MIN_US &&
             KeGetCurrentIrql() <= APC_LEVEL;
    limitUs = (LONGLONG)RK3XSPI_XFER_TIMEOUT_US;
    if (KeGetCurrentIrql() <= APC_LEVEL) {
        // Above APC_LEVEL the transfer spins: no more than the fixed limit there.
        limitUs += 2 * (LONGLONG)expectedUs;
    }
    sleep = !useIrq &&
            (RK3XSPI_INPUT_CLK_HZ / Target->Baudr) < RK3XSPI_SLEEP_BELOW_HZ &&
            KeGetCurrentIrql() == PASSIVE_LEVEL;

    //
    // Configure frame format / mode once (controller must be disabled to write
    // the config registers).
    //
    RkSpiWrite(regs, RKSPI_SSIENR, 0);

    cr0 = RKSPI_CR0_DFS_8BIT | RKSPI_CR0_FRF_SPI | RKSPI_CR0_XFM_TR |
          RKSPI_CR0_OPM_MASTER | RKSPI_CR0_FBM_MSB | RKSPI_CR0_CSM_KEEP |
          RKSPI_CR0_SSD_ONE | RKSPI_CR0_EM_BIG | RKSPI_CR0_BHT_8BIT;
    if (Target->CpolHigh) {
        cr0 |= RKSPI_CR0_SCPOL;
    }
    if (Target->CphaSecond) {
        cr0 |= RKSPI_CR0_SCPH;
    }
    RkSpiWrite(regs, RKSPI_CTRLR0, cr0);
    RkSpiWrite(regs, RKSPI_BAUDR, Target->Baudr);

    start = KeQueryPerformanceCounter(&freq);

    while (done < Length) {
        ULONG chunk = Length - done;
        PUCHAR tx = (Tx != NULL) ? Tx + done : NULL;
        PUCHAR rx = (Rx != NULL) ? Rx + done : NULL;

        if (chunk > RKSPI_MAX_FRAMES) {
            chunk = RKSPI_MAX_FRAMES;
        }

        RkSpiWrite(regs, RKSPI_SSIENR, 0);
        RkSpiWrite(regs, RKSPI_CTRLR1, chunk - 1);

        if (useIrq) {
            //
            // The interrupt fires when RXFLR > RXFTLR; a threshold of a full
            // FIFO does not work (spi-rockchip.c), hence half the FIFO for
            // long chunks.
            //
            ULONG ftl = (chunk < Ctx->FifoLen) ? chunk : Ctx->FifoLen / 2;

            RkSpiWrite(regs, RKSPI_RXFTLR, ftl - 1);
            RkSpiWrite(regs, RKSPI_ICR, RKSPI_ICR_ALL);
            RkSpiWrite(regs, RKSPI_SSIENR, RKSPI_SSIENR_ENABLE);
            status = Rk3xSpiChunkIrq(Ctx, Target, tx, rx, chunk, ftl, start, freq, limitUs);
        } else {
            RkSpiWrite(regs, RKSPI_SSIENR, RKSPI_SSIENR_ENABLE);
            RkSpiWrite(regs, RKSPI_SER, RKSPI_SER_CS(Target->ChipSelect)); // assert CS + start
            status = Rk3xSpiChunkPolled(Ctx, tx, rx, chunk, start, freq, limitUs, sleep);
        }
        if (!NT_SUCCESS(status)) {
            break;
        }

        done += chunk;
    }

    RkSpiWrite(regs, RKSPI_IMR, 0);
    RkSpiWrite(regs, RKSPI_SER, 0);       // release CS
    RkSpiWrite(regs, RKSPI_SSIENR, 0);    // disable
    return status;
}
