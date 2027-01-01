// SPDX-License-Identifier: BSD-2-Clause-Patent
// app/umdname.h: only the fourth string changes, and odd values are refused.
#include <stdio.h>
#include <string.h>
#include "umdname.h"
#define V(s) s, sizeof(s) / sizeof(wchar_t)    // with the last zero of the list
#define U L"maliumd.dll\0"
#define P L"C:\\Store\\maliwddm.inf_arm64_1\\"
static int bad, checks;
#define CHECK(c) (checks++, (c) ? 0 : (bad++, printf("umd_test.cpp:%d: %s\n", __LINE__, #c)))

int main()
{
    static const wchar_t on[] = U U U P L"malid3d12.dll\0", off[] = U U U U, mixed[] = L"a.dll\0B.dll\0" L"c.dll\0MaliUmd.DLL\0";
    wchar_t out[200], path[100];
    CHECK(umd::State(V(on)) == Umd::On && umd::State(V(off)) == Umd::Off && umd::State(V(mixed)) == Umd::Off);
    CHECK(umd::Change(V(on), umd::kOff, out, 200) == sizeof off / sizeof *off && !memcmp(out, off, sizeof off));
    CHECK(umd::Beside(P L"malivk.json", path, 100) && umd::Same(path, P L"malid3d12.dll"));
    CHECK(umd::Change(V(off), path, out, 200) == sizeof on / sizeof *on && !memcmp(out, on, sizeof on));
    const size_t n = umd::Change(V(mixed), path, out, 200);
    CHECK(n && !memcmp(out, mixed, 18 * sizeof(wchar_t)) && umd::State(out, n) == Umd::On);
    CHECK(umd::State(U U U U L"\0", 4 * 12 + 3) == Umd::Off);    // more zeros at the end do not matter

    CHECK(umd::State(V(L"")) == Umd::Odd && umd::State(L"", 0) == Umd::Odd);
    CHECK(umd::State(V(U U U)) == Umd::Odd && umd::State(V(U U U U U)) == Umd::Odd);
    CHECK(umd::State(off, 4 * 12) == Umd::Odd && umd::State(off, 4 * 12 - 1) == Umd::Odd);    // no end
    CHECK(umd::State(V(U U L"\0" U U)) == Umd::Odd && umd::State(V(U U U U L"\0x\0")) == Umd::Odd);
    CHECK(umd::State(V(U U U L"other.dll\0")) == Umd::Odd && umd::State(V(U U U L"malid3d12.dll\0")) == Umd::Odd && umd::State(V(U U U P L"maliumd.dll\0")) == Umd::Odd);
    CHECK(!umd::Change(V(U U U), umd::kOff, out, 200) && !umd::Change(V(U U U L"other.dll\0"), umd::kOff, out, 200) && !umd::Change(V(off), L"", out, 200));
    CHECK(!umd::Change(V(on), umd::kOff, out, 48) && umd::Change(V(on), umd::kOff, out, 49) == 49);
    CHECK(!umd::Beside(L"malivk.json", path, 100) && !umd::Beside(P L"other.json", path, 100) && !umd::Beside(L"\\\\pc\\share\\malivk.json", path, 100) && !umd::Beside(P L"malivk.json", path, 30));
    printf("umd: %d checks, %d failed\n", checks, bad);
    return bad != 0;
}
