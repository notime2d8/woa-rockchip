/* One-shot, read-only dump of the RK3588 clock units, the ring oscillators and
 * memory read margins of the CPU, bus (DSU) and GPU, the bus priorities of GPU
 * and display, and the GPU's set-up registers. Loads as a legacy kernel service
 * and writes address/value pairs under its Parameters key. Writes no hardware
 * register. The GPU's and the display's blocks are read only when the power
 * unit says that they are on: a read from a block without power stops the bus. */
#include <ntddk.h>
#include <ntstrsafe.h>

enum { ALWAYS, GPU, VOP };
static const struct { ULONG base, from, to, needs; } Win[] = {
    { 0xfd7c0000, 0x000, 0x2a0, ALWAYS }, { 0xfd7c0000, 0x300, 0x5d0, ALWAYS }, { 0xfd7c0000, 0x800, 0x940, ALWAYS },
    { 0xfd7c0000, 0xc24, 0xc38, ALWAYS },                                             /* SDIO and SD card phases */
    { 0xfd5fb000, 0x098, 0x0a0, ALWAYS }, { 0xfd5fb000, 0x14c, 0x150, ALWAYS },        /* GPIO4_D, the SD slot's pins: drive, pull */
    { 0xfd5f0000, 0x010, 0x038, ALWAYS }, { 0xfd5f4000, 0x014, 0x04c, ALWAYS },        /* GPIO0: drive, pull, input */
    { 0xfd7c8000, 0x200, 0x220, ALWAYS }, { 0xfd7c8000, 0x280, 0x290, ALWAYS }, { 0xfd7c8000, 0x800, 0x810, ALWAYS },
    { 0xfd7f0000, 0x300, 0x350, ALWAYS }, { 0xfd7f0000, 0x800, 0x820, ALWAYS },
    { 0xfd810000, 0x000, 0x020, ALWAYS }, { 0xfd810000, 0x280, 0x290, ALWAYS }, { 0xfd810000, 0x300, 0x310, ALWAYS }, { 0xfd810000, 0x800, 0x810, ALWAYS },
    { 0xfd812000, 0x000, 0x020, ALWAYS }, { 0xfd812000, 0x280, 0x290, ALWAYS }, { 0xfd812000, 0x300, 0x310, ALWAYS }, { 0xfd812000, 0x800, 0x810, ALWAYS },
    { 0xfd818000, 0x000, 0x060, ALWAYS }, { 0xfd818000, 0x280, 0x290, ALWAYS }, { 0xfd818000, 0x300, 0x320, ALWAYS }, { 0xfd818000, 0x800, 0x820, ALWAYS },
    { 0xfd590000, 0x000, 0x040, ALWAYS }, { 0xfd592000, 0x000, 0x040, ALWAYS }, { 0xfd594000, 0x020, 0x080, ALWAYS }, { 0xfd598000, 0x000, 0x0a0, ALWAYS },
    { 0xfd5a0000, 0x000, 0x040, GPU },
    { 0xfdf35000, 0x000, 0x020, GPU }, { 0xfdf35000, 0x200, 0x220, GPU }, { 0xfdf35000, 0x400, 0x420, GPU }, { 0xfdf35000, 0x600, 0x620, GPU },
    { 0xfdf82000, 0x000, 0x020, VOP }, { 0xfdf82000, 0x200, 0x220, VOP },
    { 0xfb000000, 0x000, 0x060, GPU }, { 0xfb000000, 0x0a0, 0x0b0, GPU }, { 0xfb000000, 0x140, 0x170, GPU }, { 0xfb000000, 0x2c0, 0x380, GPU }, { 0xfb000000, 0x700, 0x708, GPU }, { 0xfb000000, 0xf00, 0xf10, GPU },
    { 0xfb002000, 0x400, 0x418, GPU }, { 0xfb002000, 0x428, 0x458, GPU }, { 0xfb002000, 0x468, 0x498, GPU }, { 0xfb002000, 0x4a8, 0x4c0, GPU },
};
static ULONG Pairs[2 * 2048];
static WCHAR ParamsBuf[512];

static void Unload(PDRIVER_OBJECT d) { UNREFERENCED_PARAMETER(d); }

static volatile ULONG *Map(ULONG at)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = at;
    return (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING reg)
{
    UNICODE_STRING params;
    ULONG n = 0, on = 0;
    volatile ULONG *pmu = Map(0xfd8d8000);

    driver->DriverUnload = Unload;
    RtlInitEmptyUnicodeString(&params, ParamsBuf, sizeof ParamsBuf - sizeof(WCHAR));
    RtlAppendUnicodeStringToString(&params, reg);
    RtlAppendUnicodeToString(&params, L"\\Parameters");
    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, params.Buffer);
    if (!pmu) return STATUS_INSUFFICIENT_RESOURCES;

    for (ULONG i = 0; i < ARRAYSIZE(Win); i++) {
        volatile ULONG *m;
        on = pmu[0x290 / 4];   /* RK3588_PD_GPU is bit 1, RK3588_PD_VOP bit 16 */
        if ((Win[i].needs == GPU && !(on & 2)) || (Win[i].needs == VOP && !(on & 0x10000))) continue;
        m = Map(Win[i].base);
        if (!m) continue;
        for (ULONG o = Win[i].from; o < Win[i].to && n < ARRAYSIZE(Pairs) / 2; o += 4, n++) {
            Pairs[2 * n] = Win[i].base + o;
            Pairs[2 * n + 1] = m[o / 4];
        }
        MmUnmapIoSpace((PVOID)m, 0x1000);
    }
    MmUnmapIoSpace((PVOID)pmu, 0x1000);
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, params.Buffer, L"Power", REG_DWORD, &on, sizeof on);
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, params.Buffer, L"Regs", REG_BINARY, Pairs, n * 2 * sizeof(ULONG));
    return STATUS_SUCCESS;
}
