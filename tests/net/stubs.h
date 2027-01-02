/* as much of Circle as kernel/net/fat.cpp needs, on Linux */
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t s64;
#define FALSE 0
#define CLOCK_ID_EMMC 1
struct CString { std::string s; void FormatV(const char *f, va_list a) { char b[4096]; vsnprintf(b, sizeof b, f, a); s = b; } size_t GetLength() { return s.size(); } operator const char *() const { return s.c_str(); } };
struct CMachineInfo { static CMachineInfo *Get() { static CMachineInfo m; return &m; } unsigned GetClockRate(int) { return 0; } };
struct CTimer {  public: static unsigned GetClockTicks (void) { return 0; } static CTimer *Get() { static CTimer t; return &t; } int z = 0; unsigned t = 0; void SetTimeZone(int m) { z = m; } bool SetTime(unsigned n, int) { t = n; printf("clock %u\n", n); return true; } unsigned GetLocalTime() { return t + z * 60; } };
