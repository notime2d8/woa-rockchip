/*++

Copyright (c) 2026 Notime2d8

SPDX-License-Identifier: MIT

Module Name:

    mshc_sdio_logic.h

Abstract:

    SDIO decisions of dwcmshc in plain C with no Windows types, so that the
    driver and tools/mshcsdiotest compile the same code.

    - Which CMD52 is a stop/abort command, and which CMD52 ends a failed
      transfer (an SDIO card has no CMD12).
    - How a PIO transfer of any byte length maps onto the 32-bit FIFO: CMD53
      byte mode may move 1 to 512 bytes, the FIFO moves words, and the
      controller stops after BYTCNT bytes.

--*/

#ifndef MSHC_SDIO_LOGIC_H
#define MSHC_SDIO_LOGIC_H

//
// CMD52 argument: [31] write, [30:28] function, [27] read after write,
// [25:9] address, [7:0] data (SDIO Simplified Specification 5.1). CMD53 has
// the function in the same place (5.3).
//
#define MSHC_SDIO_ARG_WRITE         0x80000000u
#define MSHC_SDIO_CCCR_IO_ABORT     0x06u

static __inline unsigned int
MshcSdioArgFunction(unsigned int Argument)
{
    return (Argument >> 28) & 0x7u;
}

//
// A CMD52 is an abort only when it writes the I/O Abort register of function
// 0, the only case mainline dw_mmc flags (dw_mci_prepare_command).
//
static __inline int
MshcSdioCmd52IsAbort(unsigned int Argument)
{
    return ((Argument & MSHC_SDIO_ARG_WRITE) != 0) &&
           (MshcSdioArgFunction(Argument) == 0) &&
           (((Argument >> 9) & 0x1FFFFu) == MSHC_SDIO_CCCR_IO_ABORT);
}

//
// The CMD52 argument that ends a failed transfer, given the argument of its
// CMD53 (0 if there was none yet): the function goes to ASx (bits 2:0) of the
// I/O Abort register. Function 1 for function 0, which ASx cannot abort.
//
static __inline unsigned int
MshcSdioAbortArgument(unsigned int Cmd53Argument)
{
    unsigned int Function = MshcSdioArgFunction(Cmd53Argument);

    if (Function == 0) {
        Function = 1;
    }

    return MSHC_SDIO_ARG_WRITE | (MSHC_SDIO_CCCR_IO_ABORT << 9) | Function;
}

//
// FIFO threshold (in words) for a PIO transfer of Length bytes, given the
// usual threshold: at least one word, so that a 1-3 byte transfer still
// raises RXDR/TXDR, and never more words than the transfer has.
//
static __inline unsigned int
MshcPioThresholdWords(unsigned int Length, unsigned int Optimal)
{
    unsigned int Words = Length / 4u + ((Length % 4u) != 0);

    if (Words > Optimal) {
        Words = Optimal;
    }

    return (Words == 0) ? 1u : Words;
}

//
// One PIO step: of Remaining bytes, move at most ThresholdWords words.
// *FullWords whole words go straight to or from the buffer; *TailBytes
// (0-3) go through one bounce word. Returns the bytes consumed.
//
static __inline unsigned int
MshcPioStep(
    unsigned int Remaining,
    unsigned int ThresholdWords,
    unsigned int *FullWords,
    unsigned int *TailBytes
    )
{
    unsigned int Chunk = ThresholdWords * 4u;

    if (Chunk > Remaining) {
        Chunk = Remaining;
    }

    *FullWords = Chunk / 4u;
    *TailBytes = Chunk % 4u;

    return Chunk;
}

#endif // MSHC_SDIO_LOGIC_H
