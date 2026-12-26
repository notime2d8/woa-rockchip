// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real speed of every CPU core (a chain of dependent adds takes one cycle each) and the time of one load from L2, L3 and memory.
// Build: vktest/build.sh's clang-cl line for arm64. About 5 seconds.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
static double now(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (double)c.QuadPart / f.QuadPart; }
static double mhz(unsigned long long n) {
  unsigned long long a = 1, i = n; double t = now();
  __asm__ volatile("1:\n\t.rept 32\n\tadd %0, %0, #1\n\t.endr\n\tsubs %1, %1, #1\n\tb.ne 1b" : "+r"(a), "+r"(i) : : "cc");
  return n * 32 / (now() - t) / 1e6;
}
static double chase(char *b, size_t size) {
  size_t n = size / 64, i, j, *o = malloc(n * sizeof *o); void **p; double t; int k;
  for (i = 0; i < n; i++) o[i] = i;
  for (i = n - 1; i > 0; i--) { j = ((size_t)rand() * 32768 + rand()) % i; size_t x = o[i]; o[i] = o[j]; o[j] = x; }
  for (i = 0; i < n; i++) *(void **)(b + o[i] * 64) = b + o[(i + 1) % n] * 64;
  free(o); p = (void **)b; for (i = 0; i < n; i++) p = *p;
  t = now(); for (k = 0; k < 1000000; k++) p = *p; t = now() - t;
  if (p == (void **)1) puts(""); return t * 1000;   // ns a load
}
int main(void) {
  char *b = VirtualAlloc(NULL, 64 << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
  for (int c = 0; c < 8; c++) {
    double best = 0, t; SetThreadAffinityMask(GetCurrentThread(), 1ull << c); Sleep(1);
    for (t = now(); now() - t < 0.25;) mhz(100000);
    for (int i = 0; i < 10; i++) { double m = mhz(300000); if (m > best) best = m; }
    printf("core %d: %4.0f MHz", c, best);
    if (c == 0 || c == 4 || c == 6) printf("   ns a load: 256 KB %.1f, 1.5 MB %.1f, 64 MB %.0f", chase(b, 256 << 10), chase(b, 1536 << 10), chase(b, 64 << 20));
    puts(""); fflush(stdout);
  }
  return 0;
}
