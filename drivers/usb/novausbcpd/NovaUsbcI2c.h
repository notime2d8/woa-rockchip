/** @file
 *
 *  How the Windows USB-C driver (novausbcpd) reaches the Indiedroid Nova's
 *  FUSB302.  The chip shares I2C6 with the clock chip, which the firmware
 *  reads for the OS, so the OS never drives that bus: each FUSB302 register
 *  transfer is a read of a synthetic UEFI variable, and the variable's name
 *  is the request.  The firmware (NovaUsbcRuntimeDxe) does the transfer
 *  under the lock I2cDxe holds for its own; nothing is ever stored.
 *
 *    NovaUsbcI              the NOVA_USBC_INFO below
 *    NovaUsbcR<reg><len>    a status byte, then len bytes read from reg
 *    NovaUsbcW<reg><data>   data written to reg; a status byte
 *
 *  Every number is two hex digits per byte.  The status is in the data
 *  (NOVA_USBC_OK, _BUSY, _NAK), so that nothing depends on how the OS
 *  translates EFI errors.  EFI_NOT_FOUND: a firmware without this, or no
 *  lock.
 *
 *  Plain C: the driver and the host test include this file as it is.
 *
 *  Copyright (c) 2026, Notime2d8
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#ifndef NOVA_USBC_I2C_H_
#define NOVA_USBC_I2C_H_

#define NOVA_USBC_GUID \
  { 0x2a6c1f7e, 0x93d4, 0x4b0e, { 0x8c, 0x51, 0x7f, 0x02, 0xd6, 0x3b, 0xe9, 0x84 } }

#define NOVA_USBC_VERSION      1u
#define NOVA_USBC_INFO_LOCK    1u    /* the bus lock is shared with I2cDxe */
#define NOVA_USBC_MAX_READ     32u
#define NOVA_USBC_MAX_WRITE    30u
#define NOVA_USBC_NAME_CHARS   (8u + 1u + 2u + 2u * NOVA_USBC_MAX_WRITE + 1u)
#define NOVA_USBC_LAST_REG     0x43u /* FIFOS */

#define NOVA_USBC_OK           0u
#define NOVA_USBC_BUSY         1u    /* nothing was sent, ask again */
#define NOVA_USBC_NAK          2u    /* not acknowledged */

typedef struct {
  unsigned int    Version;
  unsigned int    Flags;
  unsigned int    Transfers;
  unsigned int    Naks;     /* not acknowledged or timed out */
  unsigned int    Waits;    /* transfers that waited for the lock */
  unsigned int    Busy;     /* transfers answered NOVA_USBC_BUSY */
} NOVA_USBC_INFO;

typedef struct {
  char             Op;      /* 'I', 'R' or 'W' */
  unsigned char    Reg;
  unsigned char    Len;
  unsigned char    Data[NOVA_USBC_MAX_WRITE];
} NOVA_USBC_REQUEST;

static __inline unsigned int
NovaUsbcPutHex (
  unsigned short  *Out,
  unsigned int    V
  )
{
  static const char  Digit[] = "0123456789ABCDEF";

  Out[0] = (unsigned short)Digit[(V >> 4) & 0xF];
  Out[1] = (unsigned short)Digit[V & 0xF];
  return 2;
}

/* 0 to 255, or -1. */
static __inline int
NovaUsbcGetHex (
  const unsigned short  *In
  )
{
  int           V = 0;
  unsigned int  i;

  for (i = 0; i < 2; i++) {
    if ((In[i] >= '0') && (In[i] <= '9')) {
      V = V * 16 + (In[i] - '0');
    } else if ((In[i] >= 'A') && (In[i] <= 'F')) {
      V = V * 16 + (In[i] - 'A' + 10);
    } else {
      return -1;
    }
  }

  return V;
}

/* The name of a request, NUL terminated, in Out[NOVA_USBC_NAME_CHARS].
   Its length without the NUL, or 0 for a bad request. */
static __inline unsigned int
NovaUsbcName (
  unsigned short       *Out,
  char                 Op,
  unsigned int         Reg,
  const unsigned char  *Data,
  unsigned int         Len
  )
{
  static const char  Prefix[] = "NovaUsbc";
  unsigned int       n        = 0;
  unsigned int       i;

  if ((Op != 'I') &&
      ((Reg == 0) || (Reg > NOVA_USBC_LAST_REG) || (Len == 0) ||
       (Len > ((Op == 'W') ? NOVA_USBC_MAX_WRITE : NOVA_USBC_MAX_READ))))
  {
    return 0;
  }

  for (i = 0; Prefix[i] != 0; i++) {
    Out[n++] = (unsigned short)Prefix[i];
  }

  Out[n++] = (unsigned short)Op;
  if (Op != 'I') {
    n += NovaUsbcPutHex (&Out[n], Reg);
    if (Op == 'R') {
      n += NovaUsbcPutHex (&Out[n], Len);
    } else {
      for (i = 0; i < Len; i++) {
        n += NovaUsbcPutHex (&Out[n], Data[i]);
      }
    }
  }

  Out[n] = 0;
  return n;
}

/* Nonzero if Name is a well-formed request. */
static __inline int
NovaUsbcParse (
  const unsigned short  *Name,
  NOVA_USBC_REQUEST     *Req
  )
{
  static const char  Prefix[] = "NovaUsbc";
  unsigned int       i;
  int                V;

  for (i = 0; Prefix[i] != 0; i++) {
    if (Name[i] != (unsigned short)Prefix[i]) {
      return 0;
    }
  }

  Name    += i;
  Req->Reg = 0;
  Req->Len = 0;
  if ((Name[0] == 'I') && (Name[1] == 0)) {
    Req->Op = 'I';
    return 1;
  }

  if ((Name[0] != 'R') && (Name[0] != 'W')) {
    return 0;
  }

  Req->Op = (char)Name[0];
  V       = NovaUsbcGetHex (&Name[1]);    /* stops at a NUL: not a digit */
  if ((V <= 0) || (V > (int)NOVA_USBC_LAST_REG)) {
    return 0;
  }

  Req->Reg = (unsigned char)V;
  Name    += 3;
  if (Req->Op == 'R') {
    V = NovaUsbcGetHex (Name);
    if ((V <= 0) || (V > (int)NOVA_USBC_MAX_READ) || (Name[2] != 0)) {
      return 0;
    }

    Req->Len = (unsigned char)V;
    return 1;
  }

  for (i = 0; Name[0] != 0; i++, Name += 2) {
    V = NovaUsbcGetHex (Name);
    if ((V < 0) || (i >= NOVA_USBC_MAX_WRITE)) {
      return 0;
    }

    Req->Data[i] = (unsigned char)V;
  }

  Req->Len = (unsigned char)i;
  return i != 0;
}

#endif // NOVA_USBC_I2C_H_
