/* rt.h - runtime for programs compiled by `logl --bare` (Log- -> C).  Freestanding: only stdint/stddef.
   The platform part (rt_kernel.c on bare metal, rt_host.c on Linux for testing) implements everything declared at the bottom. */
#ifndef LOGL_RT_H
#define LOGL_RT_H
#include <stdint.h>
#include <stddef.h>

/* ---------------------------------------------------------------- numbers (same rules as the interpreter) */
void rt_panic(const char *msg) __attribute__((noreturn));
static inline long long rt_L(double d){ if(d != d) return 0; if(d > 9.2e18) d = 9.2e18; if(d < -9.2e18) d = -9.2e18; return (long long)d; }
static inline uint64_t rt_U(double d){ if(d != d || d <= 0) return d < 0 ? (uint64_t)(long long)rt_L(d) : 0; if(d >= 1.8446744073709552e19) return ~(uint64_t)0; if(d >= 9.2e18) return (uint64_t)(d - 9.2e18) + (uint64_t)9200000000000000000ULL; return (uint64_t)d; }
static inline int32_t rt_i32(long long x){ return (int32_t)(uint32_t)(unsigned long long)x; }
static inline double rt_floor(double x){ if(x != x || x >= 4.5e15 || x <= -4.5e15) return x; double t = (double)(long long)x; return t > x ? t - 1 : t; }
static inline double rt_ceil(double x){ double f = rt_floor(x); return f < x ? f + 1 : f; }
static inline double rt_trunc(double x){ return x < 0 ? rt_ceil(x) : rt_floor(x); }
static inline double rt_fmod(double a, double b){
  if(b == 0 || a != a || b != b) return 0.0 / 0.0 ;
  double q = rt_trunc(a / b); double r = a - q * b;
  if(r != r) return r; return r;
}
#if defined(__x86_64__) || defined(__i386__)
static inline double rt_sqrt(double x){ if(x < 0) return 0.0 / 0.0; double r; __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x)); return r; }
#else   /* hosted test runtime on other CPUs (ARM64 CI ...): the compiler's builtin */
static inline double rt_sqrt(double x){ if(x < 0) return 0.0 / 0.0; return __builtin_sqrt(x); }
#endif
static inline double rt_pow(double a, double b){
  if(b == rt_floor(b) && b >= -1024 && b <= 1024){ int neg = b < 0; long long n = (long long)(neg ? -b : b); double r = 1, base = a; while(n){ if(n & 1) r *= base; base *= base; n >>= 1; } return neg ? 1 / r : r; }
  if(b == 0.5) return rt_sqrt(a);
  return 0.0 / 0.0;   /* general real exponents are not available without libm */
}
static inline double rt_bnot(double a){ return (double)rt_i32(~rt_L(a)); }
static inline double rt_band(double a, double b){ return (double)rt_i32(rt_L(a) & rt_L(b)); }
static inline double rt_bor(double a, double b){ return (double)rt_i32(rt_L(a) | rt_L(b)); }
static inline double rt_bxor(double a, double b){ return (double)rt_i32(rt_L(a) ^ rt_L(b)); }
static inline double rt_shl(double a, double b){ return (double)rt_i32((long long)((unsigned long long)rt_L(a) << (rt_L(b) & 31))); }
static inline double rt_shr(double a, double b){ return (double)(rt_i32(rt_L(a)) >> (rt_L(b) & 31)); }
static inline double rt_ushr(double a, double b){ return (double)((rt_L(a) & 0xFFFFFFFFLL) >> (rt_L(b) & 31)); }
static inline double rt_m_abs(double x){ return x < 0 ? -x : x; }
static inline double rt_m_floor(double x){ return rt_floor(x); }
static inline double rt_m_ceil(double x){ return rt_ceil(x); }
static inline double rt_m_trunc(double x){ return rt_trunc(x); }
static inline double rt_m_round(double x){ return rt_floor(x + 0.5); }
static inline double rt_m_sqrt(double x){ return rt_sqrt(x); }
static inline double rt_m_pow(double a, double b){ return rt_pow(a, b); }
static inline double rt_m_min(double a, double b){ return a < b ? a : b; }
static inline double rt_m_max(double a, double b){ return a > b ? a : b; }
static inline double rt_m_sign(double x){ return x > 0 ? 1 : x < 0 ? -1 : x; }
static inline double rt_m_clamp(double x, double lo, double hi){ return x < lo ? lo : x > hi ? hi : x; }
static inline double rt_m_fround(double x){ return (double)(float)x; }
static inline double rt_m_bit(double v, double n){ return (double)(((uint64_t)rt_L(v) >> (rt_L(n) & 63)) & 1); }
static inline double rt_m_lo32(double v){ return (double)(uint32_t)(uint64_t)rt_L(v); }
static inline double rt_m_hi32(double v){ return (double)(uint32_t)((uint64_t)rt_L(v) >> 32); }
static inline double rt_m_rol(double v, double n){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); int k = (int)rt_L(n) & 31; return (double)(uint32_t)((x << k) | (x >> ((32 - k) & 31))); }
static inline double rt_m_ror(double v, double n){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); int k = (int)rt_L(n) & 31; return (double)(uint32_t)((x >> k) | (x << ((32 - k) & 31))); }
static inline double rt_m_bswap(double v){ return (double)__builtin_bswap32((uint32_t)(uint64_t)rt_L(v)); }
static inline double rt_m_bswap16(double v){ uint64_t x = (uint64_t)rt_L(v); return (double)(uint16_t)(((x & 0xFF) << 8) | ((x >> 8) & 0xFF)); }
static inline double rt_m_popcount(double v){ uint64_t x = (uint64_t)rt_L(v); int n = 0; while(x){ x &= x - 1; n++; } return (double)n; }
static inline double rt_m_clz(double v){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); return x ? (double)__builtin_clz(x) : 32.0; }
static inline double rt_m_ctz(double v){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); return x ? (double)__builtin_ctz(x) : 32.0; }
static inline double rt_m_wrap8(double v){ return (double)(uint8_t)rt_L(v); }
static inline double rt_m_wrap16(double v){ return (double)(uint16_t)rt_L(v); }
static inline double rt_m_wrap32(double v){ return (double)(uint32_t)rt_L(v); }
static inline double rt_m_sext8(double v){ return (double)(int8_t)rt_L(v); }
static inline double rt_m_sext16(double v){ return (double)(int16_t)rt_L(v); }
static inline double rt_m_sext32(double v){ return (double)(int32_t)rt_L(v); }
static uint64_t rt_rng = 88172645463325252ULL;
static inline double rt_m_random(void){ rt_rng ^= rt_rng << 13; rt_rng ^= rt_rng >> 7; rt_rng ^= rt_rng << 17; return (double)(rt_rng >> 11) / 9007199254740992.0; }

/* ---------------------------------------------------------------- text */
static inline int rt_strlen(const char *s){ int n = 0; while(s[n]) n++; return n; }
static inline int rt_strcmp(const char *a, const char *b){ while(*a && *a == *b){ a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
static inline int rt_streq(const char *a, const char *b){ return rt_strcmp(a, b) == 0; }
static inline void rt_scpy(char *d, int cap, const char *s){ int i = 0; while(s[i] && i < cap - 1){ d[i] = s[i]; i++; } d[i] = 0; }
#define SB_CAP 1024
static char rt_sb[SB_CAP]; static int rt_sbn;
static inline void sb_reset(void){ rt_sbn = 0; rt_sb[0] = 0; }
static inline void sb_c(char c){ if(rt_sbn < SB_CAP - 1){ rt_sb[rt_sbn++] = c; rt_sb[rt_sbn] = 0; } }
static inline void sb_s(const char *s){ while(*s) sb_c(*s++); }
static inline const char *sb_get(void){ return rt_sb; }
static inline void sb_b(double v){ sb_s(v != 0 ? "true" : "false"); }
static inline void sb_n(double v){
  if(v != v){ sb_s("NaN"); return; }
  if(v > 9.2e18){ sb_s("Infinity"); return; } if(v < -9.2e18){ sb_s("-Infinity"); return; }
  if(v < 0){ sb_c('-'); v = -v; }
  unsigned long long ip = (unsigned long long)v; double fr = v - (double)ip;
  unsigned long long f9 = (unsigned long long)(fr * 1e9 + 0.5); if(f9 >= 1000000000ULL){ ip++; f9 = 0; }
  char t[24]; int n = 0; if(!ip) t[n++] = '0'; while(ip){ t[n++] = (char)('0' + ip % 10); ip /= 10; } while(n) sb_c(t[--n]);
  if(f9){ char d[9]; for(int i = 8; i >= 0; i--){ d[i] = (char)('0' + f9 % 10); f9 /= 10; } int e = 9; while(e > 0 && d[e - 1] == '0') e--; sb_c('.'); for(int i = 0; i < e; i++) sb_c(d[i]); }
}
static char rt_tmpb[8][SB_CAP]; static int rt_tmpi;
static inline char *rt_tmp(void){ rt_tmpi = (rt_tmpi + 1) & 7; return rt_tmpb[rt_tmpi]; }
static inline const char *rt_slice(const char *s, double a, double b, int hasb){
  long long len = rt_strlen(s), st = rt_L(a), en = hasb ? rt_L(b) : len;
  if(st < 0){ st += len; if(st < 0) st = 0; } if(st > len) st = len; if(en < 0){ en += len; if(en < 0) en = 0; } if(en > len) en = len; if(en < st) en = st;
  char *t = rt_tmp(); long long n = en - st; if(n > SB_CAP - 1) n = SB_CAP - 1; for(long long i = 0; i < n; i++) t[i] = s[st + i]; t[n] = 0; return t;
}
static inline double rt_charcode(const char *s, double i){ long long k = rt_L(i); if(k < 0 || k >= rt_strlen(s)) rt_panic("Index out of range"); return (double)(unsigned char)s[k]; }
static inline double rt_indexof(const char *s, const char *t){ int n = rt_strlen(s), m = rt_strlen(t); for(int i = 0; i + m <= n; i++){ int j = 0; while(j < m && s[i + j] == t[j]) j++; if(j == m) return i; } return -1; }
static inline double rt_includes(const char *s, const char *t){ return rt_indexof(s, t) >= 0; }
static inline const char *rt_upper(const char *s){ char *t = rt_tmp(); int i = 0; for(; s[i] && i < SB_CAP - 1; i++) t[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i]; t[i] = 0; return t; }
static inline const char *rt_lower(const char *s){ char *t = rt_tmp(); int i = 0; for(; s[i] && i < SB_CAP - 1; i++) t[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] + 32) : s[i]; t[i] = 0; return t; }
static inline const char *rt_trim(const char *s){ int a = 0, b = rt_strlen(s); while(a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) a++; while(b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r')) b--; return rt_slice(s, a, b, 1); }
static inline const char *rt_ctext(const uint32_t r[4]){ char *t = rt_tmp(); for(int i = 0; i < 16; i++){ unsigned char c = (unsigned char)(r[i / 4] >> (8 * (i % 4))); t[i] = (c >= 32 && c < 127) ? (char)c : '.'; } t[16] = 0; return t; }
#define RT_IX(i, n) rt_ix(rt_L(i), (n))
#define RT_RGB(r, g, b) ((((uint32_t)rt_L(r) & 255) << 16) | (((uint32_t)rt_L(g) & 255) << 8) | ((uint32_t)rt_L(b) & 255))

/* ---------------------------------------------------------------- platform part */
void rt_putc(char c);
static inline void sb_print(void){ for(int i = 0; rt_sb[i]; i++) rt_putc(rt_sb[i]); rt_putc('\n'); }
void rt_panic(const char *msg) __attribute__((noreturn));
void rt_stop(void) __attribute__((noreturn));
static inline int rt_ix(long long i, int n){ if(i < 0 || i >= n) rt_panic("Index out of range"); return (int)i; }
uint32_t rt_in8(long long p); uint32_t rt_in16(long long p); uint32_t rt_in32(long long p);
void rt_out8(long long p, long long v); void rt_out16(long long p, long long v); void rt_out32(long long p, long long v);
double rt_ram_r(long long addr, int size); void rt_ram_w(long long addr, int size, uint64_t v);
long long rt_alloc(long long n); void rt_free(long long addr); void rt_copy(long long dst, long long src, long long n);
void rt_cpu_halt(void); void rt_poweroff(void) __attribute__((noreturn)); void rt_reset(void) __attribute__((noreturn)); uint64_t rt_tick(void); void rt_cpuid(long long leaf, long long sub, uint32_t r[4]); const char *rt_vendor(uint32_t r[4]);
void rt_irq_enable(int on); void rt_irq_set(long long n, void (*fn)(void)); void rt_irq_raise(long long n); void rt_irq_timer(long long n, long long ms);
void rt_res(long long w, long long h); void rt_clear(uint32_t c); void rt_pixel(long long x, long long y, uint32_t c);
void rt_rect(long long x, long long y, long long w, long long h, uint32_t c, int line); void rt_line(long long x0, long long y0, long long x1, long long y1, uint32_t c);
void rt_circle(long long x, long long y, long long r, uint32_t c, int fill); void rt_text(long long x, long long y, const char *s, uint32_t c, long long size); void rt_present(void);
void rt_on_key(const char *sub, void (*fn)(void)); void rt_on_mouse(const char *sub, void (*fn)(void)); void rt_on_timer(long long ms, void (*fn)(void));
void rt_idle(void); void rt_wait_ms(double ms); void rt_wait_key(void); void rt_sound(double freq, double ms);
extern double rt_mx, rt_my, rt_mb; extern char rt_key[16]; double rt_keydown(const char *name);
void log_main(void);
#endif
