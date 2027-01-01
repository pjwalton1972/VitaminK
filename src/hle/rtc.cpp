// SPDX-License-Identifier: GPL-3.0-or-later
// The clock. A tick is a microsecond, counted from 1 January of the year 1.
#include "hle.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <strings.h>

struct Date { u16 year, month, day, hour, minute, second; u32 us; };
static_assert(sizeof(Date) == 16);
static constexpr i64 SEC = 1000000, DAY = 86400 * SEC, UNIX_DAYS = 719162; // 0001-01-01 to 1970-01-01
static constexpr u64 UNIX = u64(UNIX_DAYS) * DAY;

static bool leap(i64 y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int month_days(i64 y, int m) { static const u8 d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}; return m == 2 && leap(y) ? 29 : d[m - 1]; }
static i64 days_before(i64 y, int m) { // since 1 January, year 1
    i64 p = y - 1, n = p * 365 + p / 4 - p / 100 + p / 400;
    for (int i = 1; i < m; i++) n += month_days(y, i);
    return n;
}
static u32 check(const Date& d) {
    if (d.year < 1 || d.year > 9999) return 0x80251081;
    if (d.month < 1 || d.month > 12) return 0x80251082;
    if (d.day < 1 || d.day > month_days(d.year, d.month)) return 0x80251083;
    if (d.hour > 23) return 0x80251084;
    if (d.minute > 59) return 0x80251085;
    if (d.second > 59) return 0x80251086;
    return d.us > 999999 ? 0x80251087 : 0;
}
static u64 to_tick(const Date& d) {
    return u64((days_before(d.year, d.month) + d.day - 1) * DAY + ((d.hour * 60 + d.minute) * 60 + d.second) * SEC + d.us);
}
static Date from_tick(u64 t) {
    i64 days = i64(t / DAY), rest = i64(t % DAY), y = days / 366 + 1;
    while (days_before(y + 1, 1) <= days) y++;
    i64 left = days - days_before(y, 1); int m = 1;
    while (left >= month_days(y, m)) left -= month_days(y, m++);
    i64 s = rest / SEC;
    return {u16(y), u16(m), u16(left + 1), u16(s / 3600), u16(s / 60 % 60), u16(s % 60), u32(rest % SEC)};
}
template <i64 UNIT> static u32 tick_add(Env& e, Ptr<u64> out, Ptr<u64> in, i64 n) { out.write(e, in.read(e) + u64(n * UNIT)); return 0; }
template <i64 UNIT> static u32 tick_add32(Env& e, Ptr<u64> out, Ptr<u64> in, i32 n) { return tick_add<UNIT>(e, out, in, n); }
static u32 add_months(Env& e, Ptr<u64> out, Ptr<u64> in, i32 n) {
    Date d = from_tick(in.read(e)); i64 m = (i64(d.year) - 1) * 12 + d.month - 1 + n;
    if (m < 0 || m >= 9999 * 12) return 0x80251081;
    d.year = u16(m / 12 + 1); d.month = u16(m % 12 + 1);
    d.day = u16(std::min<int>(d.day, month_days(d.year, d.month)));
    out.write(e, to_tick(d)); return 0;
}
static u32 now_tick(Env& e, Ptr<u64> p) { p.write(e, UNIX + e.unix_us()); return 0; }
static u32 same(Env& e, Ptr<u64> a, Ptr<u64> b) { b.write(e, a.read(e)); return 0; } // (the system clock is set to UTC for now)

// ---- As words, the two ways the internet writes them. (The hundredths are as on the PSP, whose clock this is.)
static const char *const DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"}, *const MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static u32 say(Env& e, u32 out, u64 tick, i32 zone, bool mail) { // zone: minutes
    if (!out) return 0x80251000;
    Date d = from_tick(tick + u64(i64(zone) * 60 * SEC)); i32 z = std::abs(zone); char sign = zone < 0 ? '-' : '+'; std::string s;
    if (mail) s = fmt("%s, %02u %s %04u %02u:%02u:%02u %c%02d%02d", DAYS[(days_before(d.year, d.month) + d.day) % 7], d.day, MONTHS[d.month - 1], d.year, d.hour, d.minute, d.second, sign, z / 60, z % 60);
    else { s = fmt("%04u-%02u-%02uT%02u:%02u:%02u.%02u", d.year, d.month, d.day, d.hour, d.minute, d.second, d.us / 10000); s += zone ? fmt("%c%02d:%02d", sign, z / 60, z % 60) : "Z"; }
    std::memcpy(e.mem.host(out, u32(s.size()) + 1), s.c_str(), s.size() + 1); return 0;
}
static bool hear(const std::string& s, u64& tick) {
    const u32 BAD = ~0u; u32 y = 0, mo = 0, d = 0, h = 0, m = 0, sec = 0; int n = 0; char name[4]{}; const char* p = s.c_str(); while (*p == ' ') p++;
    auto month = [&] { for (u32 i = 0; i < 12; i++) if (!strncasecmp(name, MONTHS[i], 3)) return i + 1; return BAD; }; i64 us = 0;
    if (std::sscanf(p, "%4u-%2u-%2u%*1[Tt ]%2u:%2u:%2u%n", &y, &mo, &d, &h, &m, &sec, &n) >= 6) {}
    else if (std::sscanf(p, "%*3[A-Za-z], %2u%*1[- ]%3[A-Za-z]%*1[- ]%4u %2u:%2u:%2u%n", &d, name, &y, &h, &m, &sec, &n) >= 6 || std::sscanf(p, "%2u %3[A-Za-z] %4u %2u:%2u:%2u%n", &d, name, &y, &h, &m, &sec, &n) >= 6) mo = month();
    else if (std::sscanf(p, "%*3[A-Za-z] %3[A-Za-z] %2u %2u:%2u:%2u %4u%n", name, &d, &h, &m, &sec, &y, &n) >= 6) mo = month();
    else return false;
    if (mo > 12 || !n) return false;
    p += n; if (*p == '.') { i64 unit = SEC / 10; for (p++; *p >= '0' && *p <= '9'; p++, unit /= 10) us += (*p - '0') * unit; }
    while (*p == ' ') p++;
    i64 zone = 0; u32 zh = 0, zm = 0; if ((*p == '+' || *p == '-') && std::sscanf(p + 1, "%2u%*1[:]%2u", &zh, &zm) != 2) { zh = zm = 0; if (std::sscanf(p + 1, "%2u%2u", &zh, &zm) < 1) return false; }
    zone = i64(zh * 60 + zm) * (*p == '-' ? -1 : 1);
    Date t{u16(y), u16(mo), u16(d), u16(h), u16(m), u16(sec), u32(us)}; if (check(t)) return false;
    tick = u64(i64(to_tick(t)) - zone * 60 * SEC); return true;
}

void register_rtc(Hle& h) {
    const char* R = "SceRtcUser";
    h.add(R, "sceRtcGetTickResolution", +[](Env&) { return u32(SEC); });
    h.add(R, "sceRtcGetCurrentTick sceRtcGetCurrentNetworkTick", now_tick);
    h.add(R, "sceRtcGetCurrentClock", +[](Env& e, Ptr<Date> d, i32 zone) { d.write(e, from_tick(UNIX + e.unix_us() + u64(i64(zone) * 60 * SEC))); return 0u; });
    h.add(R, "sceRtcGetCurrentClockLocalTime", +[](Env& e, Ptr<Date> d) { d.write(e, from_tick(UNIX + e.unix_us())); return 0u; });
    h.add(R, "sceRtcConvertUtcToLocalTime sceRtcConvertLocalTimeToUtc", same);
    h.add(R, "sceRtcSetTick", +[](Env& e, Ptr<Date> d, Ptr<u64> t) { d.write(e, from_tick(t.read(e))); return 0u; });
    h.add(R, "sceRtcGetTick", +[](Env& e, Ptr<Date> d, Ptr<u64> t) { Date x = d.read(e); u32 r = check(x); if (!r) t.write(e, to_tick(x)); return r; });
    h.add(R, "sceRtcSetTime_t", +[](Env& e, Ptr<Date> d, u32 t) { d.write(e, from_tick(UNIX + u64(t) * SEC)); return 0u; });
    h.add(R, "sceRtcGetTime_t", +[](Env& e, Ptr<Date> d, Ptr<u32> t) { Date x = d.read(e); u32 r = check(x); u64 k = r ? 0 : to_tick(x); t.write(e, k < UNIX ? 0 : u32((k - UNIX) / SEC)); return r; });
    h.add(R, "sceRtcSetTime64_t", +[](Env& e, Ptr<Date> d, u64 t) { d.write(e, from_tick(UNIX + t * SEC)); return 0u; });
    h.add(R, "sceRtcGetTime64_t", +[](Env& e, Ptr<Date> d, Ptr<u64> t) { Date x = d.read(e); u32 r = check(x); u64 k = r ? 0 : to_tick(x); t.write(e, k < UNIX ? 0 : (k - UNIX) / SEC); return r; });
    h.add(R, "sceRtcGetWin32FileTime", +[](Env& e, Ptr<Date> d, Ptr<u64> t) { Date x = d.read(e); u32 r = check(x); u64 k = r ? 0 : to_tick(x); const u64 start = u64(days_before(1601, 1)) * DAY; t.write(e, k < start ? 0 : (k - start) * 10); return r; });
    h.add(R, "sceRtcSetWin32FileTime", +[](Env& e, Ptr<Date> d, u64 t) { d.write(e, from_tick(u64(days_before(1601, 1)) * DAY + t / 10)); return 0u; });
    h.add(R, "sceRtcCheckValid", +[](Env& e, Ptr<Date> d) { return check(d.read(e)); });
    h.add(R, "sceRtcIsLeapYear", +[](Env&, i32 y) { return y < 1 ? 0x80251081u : u32(leap(y)); });
    h.add(R, "sceRtcGetDaysInMonth", +[](Env&, i32 y, i32 m) { return y < 1 ? 0x80251081u : m < 1 || m > 12 ? 0x80251082u : u32(month_days(y, m)); });
    h.add(R, "sceRtcGetDayOfWeek", +[](Env&, i32 y, i32 m, i32 d) { return y < 1 ? 0x80251081u : m < 1 || m > 12 ? 0x80251082u : u32((days_before(y, m) + d) % 7); });
    h.add(R, "sceRtcCompareTick", +[](Env& e, Ptr<u64> a, Ptr<u64> b) { u64 x = a.read(e), y = b.read(e); return x < y ? -1 : i32(x > y); });
    h.add(R, "sceRtcTickAddTicks sceRtcTickAddMicroseconds", tick_add<1>);
    h.add(R, "sceRtcTickAddSeconds", tick_add<SEC>); h.add(R, "sceRtcTickAddMinutes", tick_add<60 * SEC>);
    h.add(R, "sceRtcTickAddHours", tick_add32<3600 * SEC>); h.add(R, "sceRtcTickAddDays", tick_add32<DAY>); h.add(R, "sceRtcTickAddWeeks", tick_add32<7 * DAY>);
    h.add(R, "sceRtcTickAddMonths", add_months);
    h.add(R, "sceRtcFormatRFC2822", +[](Env& e, u32 out, Ptr<u64> t, i32 zone) { return say(e, out, t.read(e), zone, true); }); h.add(R, "sceRtcFormatRFC2822LocalTime", +[](Env& e, u32 out, Ptr<u64> t) { return say(e, out, t.read(e), 0, true); });
    h.add(R, "sceRtcFormatRFC3339", +[](Env& e, u32 out, Ptr<u64> t, i32 zone) { return say(e, out, t.read(e), zone, false); }); h.add(R, "sceRtcFormatRFC3339LocalTime", +[](Env& e, u32 out, Ptr<u64> t) { return say(e, out, t.read(e), 0, false); });
    h.add(R, "sceRtcParseDateTime sceRtcParseRFC3339", +[](Env& e, Ptr<u64> t, Str s) -> u32 { u64 k; if (!t || !hear(s.get(e), k)) return 0x80251011; t.write(e, k); return 0; });
    h.add(R, "sceRtcTickAddYears", +[](Env& e, Ptr<u64> o, Ptr<u64> i, i32 n) { return add_months(e, o, i, n * 12); });
}
