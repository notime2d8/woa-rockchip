// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
//
// What rkclock tells and takes from a program: open the device interface and
// send one of these. Speeds are in MHz, voltages in microvolts.
#pragma once

// {3E0C5B7A-6D21-4F0E-9C55-7B1A2D94E6F3}
DEFINE_GUID (GUID_DEVINTERFACE_RKCLOCK, 0x3e0c5b7a, 0x6d21, 0x4f0e, 0x9c, 0x55, 0x7b, 0x1a, 0x2d, 0x94, 0xe6, 0xf3);

#define IOCTL_RKCLOCK_STATUS  CTL_CODE (FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_RKCLOCK_SET     CTL_CODE (FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_RKCLOCK_HEAT    CTL_CODE (FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)
// For a test: one ULONG, the temperature in C from which the firmware slows
// the processor down, 30 to 85. It is 85 again after every start of Windows.
// Refused (access denied) unless the service's Parameters\TestTrip is 1.
#define IOCTL_RKCLOCK_TRIP    CTL_CODE (FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS)

// The processor's clocks as the chip counts them. Windows' own number repeats
// the speed it asked for; the clock follows the voltage and the chip's quality.
#define IOCTL_RKCLOCK_CPU     CTL_CODE (FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS)

// Whether the NPU's automatic speed counts it as busy: one ULONG, 1 or 0, or
// all ones while a fixed speed is chosen. Fails with STATUS_NOT_SUPPORTED where
// the firmware cannot tell; there is no automatic NPU speed then.
#define IOCTL_RKCLOCK_LOAD    CTL_CODE (FILE_DEVICE_UNKNOWN, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS)

// The fan, on a board whose firmware lets Windows set it; else both fail with
// STATUS_NOT_SUPPORTED. FAN_SET takes one ULONG, a RKCLOCK_FAN_ mode, and
// keeps it. Whether a fan is plugged in cannot be known: it has no speed signal.
#define IOCTL_RKCLOCK_FAN      CTL_CODE (FILE_DEVICE_UNKNOWN, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_RKCLOCK_FAN_SET  CTL_CODE (FILE_DEVICE_UNKNOWN, 0x807, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define RKCLOCK_FAN_ALWAYS_ON    0    // the firmware's numbers (ACPI_FAN_MODE_)
#define RKCLOCK_FAN_BALANCED     1
#define RKCLOCK_FAN_PERFORMANCE  2
#define RKCLOCK_FAN_QUIET        3
#define RKCLOCK_FAN_OFF          4
#define RKCLOCK_FAN_MODES        5

#define RKCLOCK_GPU    0
#define RKCLOCK_NPU    1
#define RKCLOCK_UNITS  2
#define RKCLOCK_ZONES  7      // SoC, big 0-1, big 2-3, little, centre, GPU, NPU
#define RKCLOCK_NPU_DEFAULT  300   // MHz, where the firmware has no automatic speed; else that is the default
#define RKCLOCK_NO_TEMP  (-1000000)

typedef struct {
  unsigned int    Offered;    // its fastest speed; 0: the firmware does not control this one
  unsigned int    Want;       // the setting; 0 = automatic (GPU: the profile's, NPU: 300 without work, 750 with)
  unsigned int    Cap;        // the most it may run at now; below Want while it is hot
  unsigned int    Set;        // last set by this driver, 0 none
  unsigned int    Now;        // what the clock hardware says
  unsigned int    Microvolts;
} RKCLOCK_UNIT;

typedef struct {
  unsigned int    Size;       // sizeof (RKCLOCK_STATUS)
  unsigned int    High;       // RKCLOCK_HIGH_GPU, RKCLOCK_HIGH_NPU: speeds above RKCLOCK_GPU_NORMAL, RKCLOCK_NPU_NORMAL are allowed
  unsigned int    FellBack;   // 1: Windows stopped while a fast speed was new, so the driver went back to automatic
  RKCLOCK_UNIT    Unit[RKCLOCK_UNITS];
  int             MilliC[RKCLOCK_ZONES];
} RKCLOCK_STATUS;

// The processor, which the firmware slows down by itself when it is hot.
// Firmware that does not: the request fails with STATUS_NOT_SUPPORTED.
typedef struct {
  unsigned int    Little;     // the fastest its cores may run at now, MHz
  unsigned int    Big;
  unsigned int    TripC;
} RKCLOCK_HEAT;

typedef struct {
  unsigned int    Mode;
  unsigned int    Percent;    // the speed asked for now
} RKCLOCK_FAN;

#define RKCLOCK_CLUSTERS  3    // the little cores, big 0-1, big 2-3
typedef struct {
  unsigned int    Mhz[RKCLOCK_CLUSTERS];    // at this moment, 0 unknown
} RKCLOCK_CPU;

typedef struct {
  unsigned int    Size;       // sizeof (RKCLOCK_SETTINGS)
  unsigned int    High;
  unsigned int    Want[RKCLOCK_UNITS];
} RKCLOCK_SETTINGS;
