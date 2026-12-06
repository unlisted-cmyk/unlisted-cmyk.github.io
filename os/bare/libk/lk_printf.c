/* libk printf / scanf / strtod / strtol.  Floating point output is exact: the double is expanded to its full decimal digits with a small big-integer
   and then rounded (half to even on the exact value), so %g / %.17g print exactly what glibc prints. */
#include "lk.h"
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>

typedef int (*put_fn)(void *, const char *, size_t);
int lk_vformat(put_fn put, void *ctx, const char *fmt, va_list ap);

/* ---------------------------------------------------------------- exact decimal expansion of a double */
#define NLIMB 100
static unsigned mul_small(uint32_t *b, int *n, uint32_t m){ uint64_t c = 0; for(int i = 0; i < *n; i++){ c += (uint64_t)b[i] * m; b[i] = (uint32_t)c; c >>= 32; } if(c) b[(*n)++] = (uint32_t)c; return 0; }
static uint32_t div_small(uint32_t *b, int *n, uint32_t d){ uint64_t r = 0; for(int i = *n - 1; i >= 0; i--){ r = (r << 32) | b[i]; b[i] = (uint32_t)(r / d); r %= d; } while(*n > 0 && b[*n - 1] == 0) (*n)--; return (uint32_t)r; }
/* v > 0 and finite.  Fills d with the significant digits (trailing zeros removed), returns their count; value = 0.d1d2d3... * 10^pp */
static int dbl_digits(double v, char *d, int *pp){
  uint64_t u; memcpy(&u, &v, 8); int e = (int)((u >> 52) & 0x7ff); uint64_t m = u & ((1ULL << 52) - 1);
  if(e) m |= 1ULL << 52; else e = 1; e -= 1075;
  uint32_t big[NLIMB]; int n = 0; big[n++] = (uint32_t)m; if(m >> 32) big[n++] = (uint32_t)(m >> 32); int k = 0;
  if(e >= 0){ int s = e; while(s > 0){ int t = s > 31 ? 31 : s; mul_small(big, &n, 1u << t); s -= t; } }
  else { k = -e; int s = k; while(s >= 13){ mul_small(big, &n, 1220703125u); s -= 13; } static const uint32_t p5[13] = {1, 5, 25, 125, 625, 3125, 15625, 78125, 390625, 1953125, 9765625, 48828125, 244140625}; if(s) mul_small(big, &n, p5[s]); }
  char tmp[900]; int t = 0;
  while(n > 0){ uint32_t r = div_small(big, &n, 1000000000u); for(int i = 0; i < 9; i++){ tmp[t++] = (char)('0' + r % 10); r /= 10; if(n == 0 && r == 0) break; } }
  int len = t; for(int i = 0; i < len; i++) d[i] = tmp[len - 1 - i];
  *pp = len - k; while(len > 1 && d[len - 1] == '0') len--; d[len] = 0; return len;
}
/* round the digit string d[0..n) to `keep` digits (half to even on the exact value); returns the new digit count (may be 0) and updates pp */
static int round_digits(char *d, int n, int *pp, int keep){
  if(keep >= n) return n;
  if(keep < 0){ return 0; }
  int up = 0; char c = d[keep];
  if(c > '5') up = 1; else if(c == '5'){ int more = 0; for(int i = keep + 1; i < n; i++) if(d[i] != '0'){ more = 1; break; } if(more) up = 1; else up = keep > 0 ? ((d[keep - 1] - '0') & 1) : 0; }
  n = keep;
  if(up){ int i = keep - 1; while(i >= 0 && d[i] == '9'){ d[i] = '0'; i--; } if(i >= 0) d[i]++; else { memmove(d + 1, d, (size_t)n); d[0] = '1'; n++; (*pp)++; } }
  return n;
}
static char dig_at(const char *d, int n, int i){ return i >= 0 && i < n ? d[i] : '0'; }

/* conv: 'e' 'f' 'g' (lower case; the caller upper-cases).  Writes the unsigned body, returns its length. */
static int fmt_dbl(char *o, double v, int conv, int prec, int alt){
  char d[900]; int pp = 1, n; int zero = (v == 0);
  if(zero){ d[0] = '0'; d[1] = 0; n = 1; pp = 1; } else n = dbl_digits(v, d, &pp);
  int w = 0;
  if(conv == 'g'){
    int P = prec < 0 ? 6 : (prec == 0 ? 1 : prec);
    if(!zero){ n = round_digits(d, n, &pp, P); }
    int X = zero ? 0 : pp - 1; int expo = X < -4 || X >= P;
    int fp = expo ? P - 1 : P - 1 - X;     /* digits after the point */
    if(!alt){ /* drop trailing zeros */ while(n > 1 && d[n - 1] == '0') n--; int have = expo ? n - 1 : (n > pp ? n - pp : 0); if(zero) have = 0; if(have < fp) fp = have < 0 ? 0 : have; }
    if(expo){
      o[w++] = d[0]; if(fp > 0 || alt) o[w++] = '.'; for(int i = 1; i <= fp; i++) o[w++] = dig_at(d, n, i);
      o[w++] = 'e'; o[w++] = X < 0 ? '-' : '+'; int a = X < 0 ? -X : X; if(a >= 100) o[w++] = (char)('0' + a / 100); o[w++] = (char)('0' + a / 10 % 10); o[w++] = (char)('0' + a % 10);
    } else {
      if(pp <= 0) o[w++] = '0'; else for(int i = 0; i < pp; i++) o[w++] = dig_at(d, n, i);
      if(fp > 0 || alt) o[w++] = '.'; for(int i = 0; i < fp; i++) o[w++] = dig_at(d, n, pp + i);
    }
  } else if(conv == 'e'){
    if(prec < 0) prec = 6; if(!zero) n = round_digits(d, n, &pp, prec + 1); int X = zero ? 0 : pp - 1;
    o[w++] = d[0]; if(prec > 0 || alt) o[w++] = '.'; for(int i = 1; i <= prec; i++) o[w++] = dig_at(d, n, i);
    o[w++] = 'e'; o[w++] = X < 0 ? '-' : '+'; int a = X < 0 ? -X : X; if(a >= 100) o[w++] = (char)('0' + a / 100); o[w++] = (char)('0' + a / 10 % 10); o[w++] = (char)('0' + a % 10);
  } else {
    if(prec < 0) prec = 6; if(prec > 340) prec = 340;
    if(!zero){ int keep = pp + prec; if(keep < 0){ n = 0; pp = 1; } else n = round_digits(d, n, &pp, keep); if(n == 0){ d[0] = '0'; n = 1; pp = 1; } }
    if(pp <= 0) o[w++] = '0'; else for(int i = 0; i < pp; i++) o[w++] = dig_at(d, n, i);
    if(prec > 0 || alt) o[w++] = '.'; for(int i = 0; i < prec; i++) o[w++] = dig_at(d, n, pp + i);
  }
  return w;
}

/* ---------------------------------------------------------------- vformat */
static int pad(put_fn put, void *ctx, char c, int n){ char t[32]; int tot = 0; memset(t, c, sizeof t); while(n > 0){ int k = n > 32 ? 32 : n; put(ctx, t, (size_t)k); n -= k; tot += k; } return tot; }
int lk_vformat(put_fn put, void *ctx, const char *f, va_list ap){
  int total = 0;
  while(*f){
    if(*f != '%'){ const char *s = f; while(*f && *f != '%') f++; put(ctx, s, (size_t)(f - s)); total += (int)(f - s); continue; }
    f++; int fl_m = 0, fl_p = 0, fl_s = 0, fl_a = 0, fl_z = 0, w = -1, pr = -1, lm = 0;
    for(;; f++){ if(*f == '-') fl_m = 1; else if(*f == '+') fl_p = 1; else if(*f == ' ') fl_s = 1; else if(*f == '#') fl_a = 1; else if(*f == '0') fl_z = 1; else break; }
    if(*f == '*'){ w = va_arg(ap, int); f++; if(w < 0){ fl_m = 1; w = -w; } } else if(*f >= '0' && *f <= '9'){ w = 0; while(*f >= '0' && *f <= '9') w = w * 10 + (*f++ - '0'); }
    if(*f == '.'){ f++; pr = 0; if(*f == '*'){ pr = va_arg(ap, int); f++; } else while(*f >= '0' && *f <= '9') pr = pr * 10 + (*f++ - '0'); }
    for(;; f++){ if(*f == 'l') lm = lm == 1 ? 2 : 1; else if(*f == 'h') lm = lm == -1 ? -2 : -1; else if(*f == 'z' || *f == 'j' || *f == 't') lm = 2; else if(*f == 'L') lm = 3; else if(*f == 'q') lm = 2; else break; }
    char cv = *f; if(!cv) break; f++;
    char buf[1100]; const char *body = buf; int blen = 0; char sign = 0; int zpad = 0; const char *pre = ""; int prelen = 0; int numeric = 0;
    switch(cv){
    case '%': buf[0] = '%'; blen = 1; fl_z = 0; break;
    case 'c': buf[0] = (char)va_arg(ap, int); blen = 1; fl_z = 0; break;
    case 's': { const char *s = va_arg(ap, const char *); if(!s) s = "(null)"; int l = 0; while(s[l] && (pr < 0 || l < pr)) l++; body = s; blen = l; fl_z = 0; break; }
    case 'p': { unsigned long long v = (unsigned long long)(uintptr_t)va_arg(ap, void *); if(!v){ body = "(nil)"; blen = 5; fl_z = 0; break; } char t[24]; int k = 0; do { t[k++] = "0123456789abcdef"[v & 15]; v >>= 4; } while(v); for(int i = 0; i < k; i++) buf[i] = t[k - 1 - i]; blen = k; pre = "0x"; prelen = 2; numeric = 1; break; }
    case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
      unsigned long long v; int neg = 0;
      if(cv == 'd' || cv == 'i'){ long long s = lm >= 2 ? va_arg(ap, long long) : lm == 1 ? va_arg(ap, long) : (long long)va_arg(ap, int); if(lm == -1) s = (short)s; else if(lm == -2) s = (signed char)s; if(s < 0){ neg = 1; v = 0ULL - (unsigned long long)s; } else v = (unsigned long long)s; }
      else { v = lm >= 2 ? va_arg(ap, unsigned long long) : lm == 1 ? va_arg(ap, unsigned long) : (unsigned long long)va_arg(ap, unsigned); if(lm == -1) v = (unsigned short)v; else if(lm == -2) v = (unsigned char)v; }
      unsigned base = (cv == 'x' || cv == 'X') ? 16 : cv == 'o' ? 8 : 10; const char *dg = cv == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
      char t[70]; int k = 0; while(v){ t[k++] = dg[v % base]; v /= base; }
      if(pr == 0 && k == 0){ blen = 0; } else { if(k == 0) t[k++] = '0'; }
      if(pr > k) zpad = pr - k; if(cv == 'o' && fl_a && (zpad == 0 && (k == 0 || t[k - 1] != '0'))) zpad = 1;
      for(int i = 0; i < k; i++) buf[i] = t[k - 1 - i]; blen = k;
      if((cv == 'x' || cv == 'X') && fl_a && k > 0 && !(k == 1 && buf[0] == '0')){ pre = cv == 'x' ? "0x" : "0X"; prelen = 2; }
      if(cv == 'd' || cv == 'i') sign = neg ? '-' : fl_p ? '+' : fl_s ? ' ' : 0;
      numeric = 1; if(pr >= 0) fl_z = 0; break; }
    case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
      double v = lm == 3 ? (double)va_arg(ap, long double) : va_arg(ap, double); uint64_t u; memcpy(&u, &v, 8); int neg = (int)(u >> 63); int up = cv >= 'A' && cv <= 'Z';
      sign = neg ? '-' : fl_p ? '+' : fl_s ? ' ' : 0; numeric = 1;
      if(v != v){ memcpy(buf, up ? "NAN" : "nan", 3); blen = 3; fl_z = 0; sign = fl_p ? '+' : fl_s ? ' ' : 0; break; }
      if(((u >> 52) & 0x7ff) == 0x7ff){ memcpy(buf, up ? "INF" : "inf", 3); blen = 3; fl_z = 0; break; }
      double a = neg ? -v : v; char c2 = (char)(cv | 32); if(c2 == 'a') c2 = 'e';
      blen = fmt_dbl(buf, a, c2, pr, fl_a); if(up) for(int i = 0; i < blen; i++) if(buf[i] == 'e') buf[i] = 'E';
      break; }
    case 'n': { int *p = va_arg(ap, int *); if(p) *p = total; continue; }
    default: buf[0] = '%'; buf[1] = cv; blen = 2; fl_z = 0; break;
    }
    (void)numeric;
    int len = blen + zpad + prelen + (sign ? 1 : 0); int padn = w > len ? w - len : 0;
    if(!fl_m && !(fl_z)) total += pad(put, ctx, ' ', padn);
    if(sign){ put(ctx, &sign, 1); total++; } if(prelen){ put(ctx, pre, (size_t)prelen); total += prelen; }
    if(!fl_m && fl_z) total += pad(put, ctx, '0', padn);
    if(zpad) total += pad(put, ctx, '0', zpad);
    if(blen){ put(ctx, body, (size_t)blen); total += blen; }
    if(fl_m) total += pad(put, ctx, ' ', padn);
  }
  return total;
}

typedef struct { char *b; size_t cap, n; } SS;
static int ss_put(void *c, const char *s, size_t n){ SS *x = c; for(size_t i = 0; i < n; i++){ if(x->n + 1 < x->cap) x->b[x->n] = s[i]; x->n++; } return 0; }
int vsnprintf(char *b, size_t cap, const char *f, va_list ap){ SS x = {b, cap, 0}; int r = lk_vformat(ss_put, &x, f, ap); if(cap){ b[x.n < cap ? x.n : cap - 1] = 0; } return r; }
int snprintf(char *b, size_t cap, const char *f, ...){ va_list ap; va_start(ap, f); int r = vsnprintf(b, cap, f, ap); va_end(ap); return r; }
int vsprintf(char *b, const char *f, va_list ap){ return vsnprintf(b, (size_t)1 << 30, f, ap); }
int sprintf(char *b, const char *f, ...){ va_list ap; va_start(ap, f); int r = vsnprintf(b, (size_t)1 << 30, f, ap); va_end(ap); return r; }

/* ---------------------------------------------------------------- strtod / strtol */

static int is_sp(int c){ return c == ' ' || (c >= 9 && c <= 13); }
static const char *ci_prefix(const char *s, const char *w){ while(*w){ if((*s | 32) != *w) return NULL; s++; w++; } return s; }
double strtod(const char *s, char **end){
  const char *p = s; while(is_sp(*p)) p++; int neg = 0; if(*p == '-'){ neg = 1; p++; } else if(*p == '+') p++;
  const char *q;
  if((q = ci_prefix(p, "infinity")) || (q = ci_prefix(p, "inf"))){ if(end) *end = (char *)q; return neg ? -(1.0 / 0.0) : (1.0 / 0.0); }
  if((q = ci_prefix(p, "nan"))){ if(end) *end = (char *)q; return 0.0 / 0.0; }
  unsigned long long sig = 0; int nd = 0, dropped = 0, dexp = 0, any = 0; long double big = 0;
  if(p[0] == '0' && (p[1] | 32) == 'x'){   /* hexadecimal float */
    const char *h = p + 2; long double v = 0; int hx = 0, fr = 0, seen = 0;
    for(;; h++){ int c = *h, d; if(c >= '0' && c <= '9') d = c - '0'; else if((c | 32) >= 'a' && (c | 32) <= 'f') d = (c | 32) - 'a' + 10; else if(c == '.' && !fr){ fr = 1; continue; } else break; v = v * 16 + d; seen = 1; if(fr) hx -= 4; }
    if(seen){ int e = 0; if((*h | 32) == 'p'){ const char *t = h + 1; int en = 0; if(*t == '-'){ en = 1; t++; } else if(*t == '+') t++; if(*t >= '0' && *t <= '9'){ while(*t >= '0' && *t <= '9') e = e * 10 + (*t++ - '0'); h = t; if(en) e = -e; } }
      e += hx; while(e > 0){ v *= 2; e--; } while(e < 0){ v /= 2; e++; } if(end) *end = (char *)h; return neg ? -(double)v : (double)v; }
  }
  for(;; p++){
    if(*p >= '0' && *p <= '9'){ any = 1; if(nd < 19){ if(sig || *p != '0'){ sig = sig * 10 + (unsigned)(*p - '0'); nd++; } } else { if(*p != '0') dropped = 1; dexp++; } }
    else break;
  }
  if(*p == '.'){ p++; for(;; p++){ if(*p >= '0' && *p <= '9'){ any = 1; if(nd < 19){ if(sig || *p != '0'){ sig = sig * 10 + (unsigned)(*p - '0'); nd++; } dexp--; if(!sig) { /* leading zeros after the point still shift the exponent */ } } else if(*p != '0') dropped = 1; } else break; } }
  if(!any){ if(end) *end = (char *)s; return 0.0; }
  int e10 = 0; if((*p | 32) == 'e'){ const char *t = p + 1; int en = 0; if(*t == '-'){ en = 1; t++; } else if(*t == '+') t++; if(*t >= '0' && *t <= '9'){ while(*t >= '0' && *t <= '9'){ if(e10 < 100000) e10 = e10 * 10 + (*t - '0'); t++; } if(en) e10 = -e10; p = t; } }
  if(end) *end = (char *)p; (void)dropped; (void)big;
  if(sig == 0) return neg ? -0.0 : 0.0;
  int ex = e10 + dexp; long double v = (long double)sig;
  if(ex > 0){ if(ex > 5000) v = 1.0L / 0.0L; else { long double b = 10.0L, r = 1.0L; int n = ex; while(n){ if(n & 1) r *= b; b *= b; n >>= 1; } v *= r; } }
  else if(ex < 0){ if(ex < -5000) v = 0; else { long double b = 10.0L, r = 1.0L; int n = -ex; while(n){ if(n & 1) r *= b; b *= b; n >>= 1; } v /= r; } }
  double dv = (double)v; return neg ? -dv : dv;
}
float strtof(const char *s, char **e){ return (float)strtod(s, e); }
long double strtold(const char *s, char **e){ return strtod(s, e); }
double atof(const char *s){ return strtod(s, NULL); }

static unsigned long long conv_int(const char *s, char **end, int base, int sgn, int *ovf, int *neg_out){
  const char *p = s; while(is_sp(*p)) p++; int neg = 0; if(*p == '-'){ neg = 1; p++; } else if(*p == '+') p++;
  if((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x' && ((p[2] >= '0' && p[2] <= '9') || ((p[2] | 32) >= 'a' && (p[2] | 32) <= 'f'))){ p += 2; base = 16; }
  else if(base == 0) base = p[0] == '0' ? 8 : 10;
  unsigned long long v = 0; int any = 0; *ovf = 0;
  for(;; p++){ int c = *p, d; if(c >= '0' && c <= '9') d = c - '0'; else if((c | 32) >= 'a' && (c | 32) <= 'z') d = (c | 32) - 'a' + 10; else break; if(d >= base) break;
    any = 1; if(v > (~0ULL - (unsigned)d) / (unsigned)base) *ovf = 1; else v = v * (unsigned)base + (unsigned)d; }
  if(!any){ if(end) *end = (char *)s; return 0; } if(end) *end = (char *)p; *neg_out = neg; (void)sgn; return v;
}
long long strtoll(const char *s, char **e, int b){ int ov, ng = 0; unsigned long long v = conv_int(s, e, b, 1, &ov, &ng);
  if(ov || (!ng && v > (unsigned long long)LLONG_MAX)){ errno = ERANGE; return ng ? LLONG_MIN : LLONG_MAX; } if(ng && v > (unsigned long long)LLONG_MAX + 1){ errno = ERANGE; return LLONG_MIN; } return ng ? (long long)(0ULL - v) : (long long)v; }
unsigned long long strtoull(const char *s, char **e, int b){ int ov, ng = 0; unsigned long long v = conv_int(s, e, b, 0, &ov, &ng); if(ov){ errno = ERANGE; return ~0ULL; } return ng ? 0ULL - v : v; }
long strtol(const char *s, char **e, int b){ return (long)strtoll(s, e, b); } unsigned long strtoul(const char *s, char **e, int b){ return (unsigned long)strtoull(s, e, b); }
long long __isoc23_strtoll(const char *s, char **e, int b){ return strtoll(s, e, b); } long __isoc23_strtol(const char *s, char **e, int b){ return strtol(s, e, b); }
unsigned long long __isoc23_strtoull(const char *s, char **e, int b){ return strtoull(s, e, b); } unsigned long __isoc23_strtoul(const char *s, char **e, int b){ return strtoul(s, e, b); }
int atoi(const char *s){ return (int)strtol(s, NULL, 10); } long atol(const char *s){ return strtol(s, NULL, 10); } long long atoll(const char *s){ return strtoll(s, NULL, 10); }

/* ---------------------------------------------------------------- scanf */
typedef struct { int (*get)(void *); void (*unget)(void *, int); void *ctx; int count; } SC;
static int sc_get(SC *s){ int c = s->get(s->ctx); if(c >= 0) s->count++; return c; }
static void sc_unget(SC *s, int c){ if(c >= 0){ s->unget(s->ctx, c); s->count--; } }
int lk_vscan(int (*get)(void *), void (*unget)(void *, int), void *ctx, const char *f, va_list ap){
  SC s = {get, unget, ctx, 0}; int done = 0;
  while(*f){
    if(is_sp(*f)){ int c; do { c = sc_get(&s); } while(c >= 0 && is_sp(c)); sc_unget(&s, c); while(is_sp(*f)) f++; continue; }
    if(*f != '%'){ int c = sc_get(&s); if(c != (unsigned char)*f){ sc_unget(&s, c); return done ? done : (c < 0 ? -1 : 0); } f++; continue; }
    f++; int sup = 0, w = 0, lm = 0; if(*f == '*'){ sup = 1; f++; } while(*f >= '0' && *f <= '9') w = w * 10 + (*f++ - '0'); if(!w) w = 1 << 30;
    for(;; f++){ if(*f == 'l') lm = lm == 1 ? 2 : 1; else if(*f == 'h') lm = lm == -1 ? -2 : -1; else if(*f == 'z' || *f == 'j' || *f == 't') lm = 2; else if(*f == 'L') lm = 3; else break; }
    char cv = *f++; if(!cv) break;
    if(cv == '%'){ int c = sc_get(&s); if(c != '%'){ sc_unget(&s, c); return done; } continue; }
    if(cv == 'n'){ if(!sup){ int *p = va_arg(ap, int *); *p = s.count; } continue; }
    if(cv != 'c' && cv != '[' ){ int c; do { c = sc_get(&s); } while(c >= 0 && is_sp(c)); sc_unget(&s, c); }
    if(cv == 'c'){ int n = w == (1 << 30) ? 1 : w; char *p = sup ? NULL : va_arg(ap, char *); for(int i = 0; i < n; i++){ int c = sc_get(&s); if(c < 0) return done ? done : -1; if(p) p[i] = (char)c; } if(!sup) done++; continue; }
    if(cv == 's'){ char *p = sup ? NULL : va_arg(ap, char *); int i = 0; for(;;){ int c = sc_get(&s); if(c < 0 || is_sp(c) || i >= w){ sc_unget(&s, c); break; } if(p) p[i] = (char)c; i++; } if(!i) return done ? done : -1; if(p) p[i] = 0; if(!sup) done++; continue; }
    if(cv == '['){
      int neg = 0; char set[256]; memset(set, 0, sizeof set); if(*f == '^'){ neg = 1; f++; } if(*f == ']'){ set[(unsigned char)']'] = 1; f++; }
      while(*f && *f != ']'){ if(f[1] == '-' && f[2] && f[2] != ']'){ for(int c = (unsigned char)f[0]; c <= (unsigned char)f[2]; c++) set[c] = 1; f += 3; } else set[(unsigned char)*f++] = 1; } if(*f == ']') f++;
      char *p = sup ? NULL : va_arg(ap, char *); int i = 0; for(;;){ int c = sc_get(&s); if(c < 0 || (set[c] ? neg : !neg) || i >= w){ sc_unget(&s, c); break; } if(p) p[i] = (char)c; i++; } if(!i) return done ? done : 0; if(p) p[i] = 0; if(!sup) done++; continue;
    }
    /* numbers: read the longest plausible token, then convert it */
    char tok[128]; int n = 0; int c;
    if(cv == 'd' || cv == 'i' || cv == 'u' || cv == 'x' || cv == 'X' || cv == 'o'){
      c = sc_get(&s); if((c == '+' || c == '-') && n < w){ tok[n++] = (char)c; c = sc_get(&s); }
      int base = cv == 'x' || cv == 'X' ? 16 : cv == 'o' ? 8 : cv == 'i' ? 0 : 10;
      if(c == '0' && n < w && (base == 16 || base == 0)){ tok[n++] = '0'; c = sc_get(&s); if((c | 32) == 'x' && n < w){ tok[n++] = (char)c; c = sc_get(&s); base = 16; } }
      while(c >= 0 && n < w && n < 120 && ((c >= '0' && c <= '9' && (base != 8 || c < '8')) || (base == 16 && (c | 32) >= 'a' && (c | 32) <= 'f'))){ tok[n++] = (char)c; c = sc_get(&s); }
      sc_unget(&s, c); tok[n] = 0; if(n == 0 || (n == 1 && (tok[0] == '+' || tok[0] == '-'))) return done ? done : (c < 0 ? -1 : 0);
      long long v = cv == 'u' || cv == 'x' || cv == 'X' || cv == 'o' ? (long long)strtoull(tok, NULL, base) : strtoll(tok, NULL, base);
      if(!sup){ if(lm >= 1) *va_arg(ap, long long *) = v; else if(lm == -1) *va_arg(ap, short *) = (short)v; else if(lm == -2) *va_arg(ap, signed char *) = (signed char)v; else *va_arg(ap, int *) = (int)v; done++; }
      continue;
    }
    if(cv == 'f' || cv == 'e' || cv == 'g' || cv == 'E' || cv == 'G' || cv == 'a'){
      c = sc_get(&s); int dot = 0, ex = 0, dg = 0;
      if((c == '+' || c == '-') && n < w){ tok[n++] = (char)c; c = sc_get(&s); }
      while(c >= 0 && n < w && n < 120){
        if(c >= '0' && c <= '9'){ dg = 1; tok[n++] = (char)c; } else if(c == '.' && !dot && !ex){ dot = 1; tok[n++] = '.'; }
        else if((c | 32) == 'e' && dg && !ex){ ex = 1; tok[n++] = 'e'; c = sc_get(&s); if(c == '+' || c == '-'){ tok[n++] = (char)c; } else { sc_unget(&s, c); c = '0' - 1; } }
        else if(!dg && (c | 32) == 'i'){ tok[n++] = (char)c; } else if(!dg && ((c | 32) == 'n' || (c | 32) == 'f' || (c | 32) == 'a') && n > 0){ tok[n++] = (char)c; } else break;
        c = sc_get(&s);
      }
      sc_unget(&s, c); tok[n] = 0; if(!dg && n == 0) return done ? done : (c < 0 ? -1 : 0);
      double v = strtod(tok, NULL); if(!sup){ if(lm == 1 || lm == 3) *va_arg(ap, double *) = v; else *va_arg(ap, float *) = (float)v; done++; }
      continue;
    }
    return done;
  }
  return done;
}
typedef struct { const char *p; } SIn;
static int si_get(void *c){ SIn *x = c; if(!*x->p) return -1; return (unsigned char)*x->p++; }
static void si_unget(void *c, int ch){ SIn *x = c; (void)ch; x->p--; }
int vsscanf(const char *s, const char *f, va_list ap){ SIn in = {s}; return lk_vscan(si_get, si_unget, &in, f, ap); }
int sscanf(const char *s, const char *f, ...){ va_list ap; va_start(ap, f); int r = vsscanf(s, f, ap); va_end(ap); return r; }
int __isoc23_sscanf(const char *s, const char *f, ...){ va_list ap; va_start(ap, f); int r = vsscanf(s, f, ap); va_end(ap); return r; }
