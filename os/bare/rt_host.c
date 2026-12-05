/* rt_host.c - runs a --bare program as an ordinary Linux process (for differential tests against the interpreter).
   Ports and interrupts are simulated (no hardware), the screen is an in-memory buffer. */
#include "rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
double rt_mx, rt_my, rt_mb; char rt_key[16];
double rt_keydown(const char *n){ (void)n; return 0; }
void rt_putc(char c){ putchar(c); }
void rt_panic(const char *m){ fflush(stdout); fprintf(stderr, "PANIC: %s\n", m); exit(3); }
void rt_stop(void){ fflush(stdout); exit(0); }
static uint32_t portmem[65536];
uint32_t rt_in8(long long p){ return portmem[p & 0xFFFF] & 255; } uint32_t rt_in16(long long p){ return portmem[p & 0xFFFF] & 65535; } uint32_t rt_in32(long long p){ return portmem[p & 0xFFFF]; }
void rt_out8(long long p, long long v){ portmem[p & 0xFFFF] = (uint32_t)v & 255; } void rt_out16(long long p, long long v){ portmem[p & 0xFFFF] = (uint32_t)v & 65535; } void rt_out32(long long p, long long v){ portmem[p & 0xFFFF] = (uint32_t)v; }
double rt_ram_r(long long a, int n){ uint64_t v = 0; memcpy(&v, (void *)(uintptr_t)a, (size_t)n); return (double)v; }
void rt_ram_w(long long a, int n, uint64_t v){ memcpy((void *)(uintptr_t)a, &v, (size_t)n); }
long long rt_alloc(long long n){ return (long long)(uintptr_t)calloc(1, (size_t)n); }
void rt_free(long long a){ free((void *)(uintptr_t)a); }
void rt_copy(long long d, long long s, long long n){ memmove((void *)(uintptr_t)d, (void *)(uintptr_t)s, (size_t)n); }
void rt_cpu_halt(void){ rt_stop(); }
void rt_poweroff(void){ rt_stop(); } void rt_reset(void){ rt_stop(); }
uint64_t rt_tick(void){ static uint64_t t; return t += 1000; }
void rt_cpuid(long long l, long long s, uint32_t r[4]){ (void)l; (void)s; r[0] = r[1] = r[2] = r[3] = 0; }
const char *rt_vendor(uint32_t r[4]){ (void)r; return "Host"; }
void rt_irq_enable(int on){ (void)on; } void rt_irq_set(long long n, void (*fn)(void)){ (void)n; (void)fn; }
void rt_irq_raise(long long n){ (void)n; } void rt_irq_timer(long long n, long long ms){ (void)n; (void)ms; }
static uint32_t *fb; static long long fw, fh;
void rt_res(long long w, long long h){ free(fb); fw = w; fh = h; fb = calloc((size_t)(w * h), 4); }
void rt_clear(uint32_t c){ for(long long i = 0; i < fw * fh; i++) fb[i] = c; }
void rt_pixel(long long x, long long y, uint32_t c){ if(fb && x >= 0 && y >= 0 && x < fw && y < fh) fb[y * fw + x] = c; }
void rt_rect(long long x, long long y, long long w, long long h, uint32_t c, int line){
  if(line){ rt_line(x, y, x + w - 1, y, c); rt_line(x, y + h - 1, x + w - 1, y + h - 1, c); rt_line(x, y, x, y + h - 1, c); rt_line(x + w - 1, y, x + w - 1, y + h - 1, c); return; }
  for(long long j = 0; j < h; j++) for(long long i = 0; i < w; i++) rt_pixel(x + i, y + j, c);
}
void rt_line(long long x0, long long y0, long long x1, long long y1, uint32_t c){
  long long dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0, sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
  for(;;){ rt_pixel(x0, y0, c); if(x0 == x1 && y0 == y1) break; long long e2 = 2 * e; if(e2 >= dy){ e += dy; x0 += sx; } if(e2 <= dx){ e += dx; y0 += sy; } }
}
void rt_circle(long long x, long long y, long long r, uint32_t c, int fill){ for(long long j = -r; j <= r; j++) for(long long i = -r; i <= r; i++){ long long d = i * i + j * j; if(fill ? d <= r * r : (d <= r * r && d > (r - 1) * (r - 1))) rt_pixel(x + i, y + j, c); } }
void rt_text(long long x, long long y, const char *s, uint32_t c, long long size){ (void)x; (void)y; (void)s; (void)c; (void)size; }
void rt_present(void){}
void rt_on_key(const char *s, void (*f)(void)){ (void)s; (void)f; } void rt_on_mouse(const char *s, void (*f)(void)){ (void)s; (void)f; } void rt_on_timer(long long m, void (*f)(void)){ (void)m; (void)f; }
void rt_idle(void){} void rt_wait_ms(double ms){ (void)ms; } void rt_wait_key(void){} void rt_sound(double f, double m){ (void)f; (void)m; }
int main(void){ log_main(); fflush(stdout); return 0; }
