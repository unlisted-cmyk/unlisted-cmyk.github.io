/* libk math: the x87 FPU computes in 80 bits, so the results rounded to double are almost always correctly rounded (like glibc's).
   sin/cos/tan do their own argument reduction with a 3-part pi/2 (the FPU's built-in pi is only 66 bits, which ruins sin(pi)). */
#include "lk.h"
#include <math.h>
#include <errno.h>

typedef long double LD;
#undef sin
#undef cos
#define P1 0x1.921fb54400000p+0
#define P2 0x1.0b4611a000000p-34
#define P3 0x1.898cc51701b84p-64
#define TWO_OVER_PI 0x1.45f306dc9c883p-1

static inline LD x_sin(LD x){ __asm__("fsin" : "+t"(x)); return x; }
static inline LD x_cos(LD x){ __asm__("fcos" : "+t"(x)); return x; }
static inline LD x_tan(LD x){ LD one; __asm__("fptan" : "=t"(one), "=u"(x) : "0"(x)); return x; }
static inline LD x_atan2(LD y, LD x){ LD r; __asm__("fpatan" : "=t"(r) : "u"(y), "0"(x) : "st(1)"); return r; }
static inline LD x_yl2x(LD y, LD x){ LD r; __asm__("fyl2x" : "=t"(r) : "u"(y), "0"(x) : "st(1)"); return r; }
static inline LD x_2xm1(LD x){ __asm__("f2xm1" : "+t"(x)); return x; }
static inline LD x_scale(LD x, LD e){ LD r; __asm__("fscale" : "=t"(r) : "0"(x), "u"(e)); return r; }
static inline LD x_rint(LD x){ __asm__("frndint" : "+t"(x)); return x; }
static inline LD x_sqrt(LD x){ __asm__("fsqrt" : "+t"(x)); return x; }
static inline LD x_fprem(LD x, LD y){ __asm__("1: fprem; fnstsw %%ax; sahf; jp 1b" : "+t"(x) : "u"(y) : "ax", "cc"); return x; }

static int is_nan(double x){ return x != x; }
static int is_inf(double x){ return x - x != x - x || (x > 1.7976931348623157e308) || (x < -1.7976931348623157e308); }
static const double D_INF = 1.0 / 0.0, D_NAN = 0.0 / 0.0;

/* reduce x to r in [-pi/4, pi/4] and quadrant n (x = n*pi/2 + r) */
static int reduce(double x, LD *r){
  LD k = x_rint((LD)x * (LD)TWO_OVER_PI);
  LD v = (LD)x - k * (LD)P1; v -= k * (LD)P2; v -= k * (LD)P3; *r = v;
  LD q = x_fprem(k, 4.0L); return (int)q & 3;     /* k modulo 4 */
}
double sin(double x){
  if(is_nan(x) || is_inf(x)) return D_NAN; double a = x < 0 ? -x : x; if(a < 1e-8) return x; if(a > 3e9) return (double)x_sin((LD)x);
  LD r; int n = reduce(x, &r); LD v; switch(n){ case 0: v = x_sin(r); break; case 1: v = x_cos(r); break; case 2: v = -x_sin(r); break; default: v = -x_cos(r); } return (double)v;
}
double cos(double x){
  if(is_nan(x) || is_inf(x)) return D_NAN; double a = x < 0 ? -x : x; if(a > 3e9) return (double)x_cos((LD)x);
  LD r; int n = reduce(x, &r); LD v; switch(n){ case 0: v = x_cos(r); break; case 1: v = -x_sin(r); break; case 2: v = -x_cos(r); break; default: v = x_sin(r); } return (double)v;
}
double tan(double x){
  if(is_nan(x) || is_inf(x)) return D_NAN; double a = x < 0 ? -x : x; if(a < 1e-8) return x; if(a > 3e9) return (double)x_tan((LD)x);
  LD r; int n = reduce(x, &r); LD t = x_tan(r); return (double)((n & 1) ? -1.0L / t : t);
}
double atan(double x){ if(is_nan(x)) return x; return (double)x_atan2((LD)x, 1.0L); }
double atan2(double y, double x){ if(is_nan(x) || is_nan(y)) return D_NAN; return (double)x_atan2((LD)y, (LD)x); }
double asin(double x){ if(is_nan(x) || x > 1 || x < -1) return D_NAN; LD a = (LD)x; return (double)x_atan2(a, x_sqrt((1.0L - a) * (1.0L + a))); }
double acos(double x){ if(is_nan(x) || x > 1 || x < -1) return D_NAN; LD a = (LD)x; return (double)x_atan2(x_sqrt((1.0L - a) * (1.0L + a)), a); }

static LD exp2l_(LD y){   /* 2^y */
  if(y > 16384.0L) return (LD)D_INF; if(y < -16446.0L) return 0.0L;
  LD n = x_rint(y), f = y - n; LD m = x_2xm1(f) + 1.0L; return x_scale(m, n);
}
double exp(double x){
  if(is_nan(x)) return x; if(x > 709.8) return D_INF; if(x < -745.2) return 0.0;
  return (double)exp2l_((LD)x * 1.442695040888963407359924681001892137L);
}
double exp2(double x){ if(is_nan(x)) return x; return (double)exp2l_((LD)x); }
double log2(double x){ if(is_nan(x) || x < 0) return D_NAN; if(x == 0) return -D_INF; if(is_inf(x)) return x; return (double)x_yl2x(1.0L, (LD)x); }
double log(double x){ if(is_nan(x) || x < 0) return D_NAN; if(x == 0) return -D_INF; if(is_inf(x)) return x; if(x == 1) return 0.0; return (double)x_yl2x(0.693147180559945309417232121458176568L, (LD)x); }
double log10(double x){ if(is_nan(x) || x < 0) return D_NAN; if(x == 0) return -D_INF; if(is_inf(x)) return x; return (double)x_yl2x(0.301029995663981195213738894724493027L, (LD)x); }
double sqrt(double x){ if(x < 0) return D_NAN; double r; __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x)); return r; }
double fabs(double x){ return x < 0 ? -x : (x == 0 ? 0.0 : x); }

double floor(double x){ if(is_nan(x) || x >= 4.5e15 || x <= -4.5e15) return x; double t = (double)(long long)x; return t > x ? t - 1 : t; }
double ceil(double x){ double f = floor(x); return f < x ? f + 1 : f; }
double trunc(double x){ return x < 0 ? ceil(x) : floor(x); }
double nearbyint(double x){ if(is_nan(x) || x >= 4.5e15 || x <= -4.5e15) return x; return (double)x_rint((LD)x); }
double rint(double x){ return nearbyint(x); }
double round(double x){ if(is_nan(x) || x >= 4.5e15 || x <= -4.5e15) return x; return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }
long lround(double x){ return (long)round(x); } long long llround(double x){ return (long long)round(x); }
double fmod(double a, double b){ if(is_nan(a) || is_nan(b) || b == 0 || is_inf(a)) return D_NAN; if(is_inf(b)) return a; return (double)x_fprem((LD)a, (LD)b); }
double fmax(double a, double b){ if(is_nan(a)) return b; if(is_nan(b)) return a; return a > b ? a : b; }
double fmin(double a, double b){ if(is_nan(a)) return b; if(is_nan(b)) return a; return a < b ? a : b; }
double hypot(double a, double b){ return (double)x_sqrt((LD)a * (LD)a + (LD)b * (LD)b); }
double cbrt(double x){
  if(x == 0 || is_nan(x) || is_inf(x)) return x; LD a = x < 0 ? -(LD)x : (LD)x;
  LD r = exp2l_(x_yl2x(1.0L, a) / 3.0L); r = r - (r * r * r - a) / (3.0L * r * r);     /* one Newton step in 80 bits makes perfect cubes exact */
  return (double)(x < 0 ? -r : r);
}
double pow(double x, double y){
  if(y == 0 || x == 1) return 1.0; if(is_nan(x) || is_nan(y)) return D_NAN;
  int yint = (y == floor(y)) && y > -9e15 && y < 9e15; int yodd = yint && fmod(y, 2.0) != 0;
  if(x == 0){ if(y > 0) return yodd ? x : 0.0; return yodd && 1.0 / x < 0 ? -D_INF : D_INF; }
  if(is_inf(y)){ double a = fabs(x); if(a == 1) return 1.0; return (y > 0) == (a > 1) ? D_INF : 0.0; }
  if(is_inf(x)){ if(x > 0) return y > 0 ? D_INF : 0.0; if(y > 0) return yodd ? -D_INF : D_INF; return yodd ? -0.0 : 0.0; }
  if(x < 0 && !yint) return D_NAN;
  if(yint && y >= -2048 && y <= 2048){      /* small integer exponent: repeated squaring in 80 bits */
    long long n = (long long)(y < 0 ? -y : y); LD b = (LD)x, r = 1.0L; while(n){ if(n & 1) r *= b; b *= b; n >>= 1; } if(y < 0) r = 1.0L / r; return (double)r;
  }
  LD a = x < 0 ? -(LD)x : (LD)x; LD r = exp2l_((LD)y * x_yl2x(1.0L, a)); if(x < 0 && yodd) r = -r; return (double)r;
}
