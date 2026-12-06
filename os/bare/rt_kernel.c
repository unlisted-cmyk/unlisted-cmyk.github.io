/* rt_kernel.c - bare-metal runtime (x86-64) for programs compiled by `logl --bare`.
   Serial COM1 + console (VGA text or framebuffer), PIC/PIT, PS/2 keyboard and mouse, heap, software canvas, event loop. */
#include "rt.h"
#include "font.h"

extern char _end[];
extern void *isr_table[256];
void *memset(void *d, int c, size_t n){ void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memcpy(void *d, const void *s, size_t n){ void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); return r; }
void *memmove(void *d, const void *s, size_t n){
  if((uintptr_t)d <= (uintptr_t)s || (uintptr_t)d >= (uintptr_t)s + n) return memcpy(d, s, n);
  unsigned char *dd = (unsigned char *)d + n; const unsigned char *ss = (const unsigned char *)s + n; while(n--) *--dd = *--ss; return d;
}
int memcmp(const void *a, const void *b, size_t n){ const unsigned char *x = a, *y = b; while(n--){ if(*x != *y) return *x - *y; x++; y++; } return 0; }

static inline void outb(uint16_t p, uint8_t v){ __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v){ __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v){ __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p){ uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p){ uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p){ uint32_t v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }
uint32_t rt_in8(long long p){ return inb((uint16_t)p); } uint32_t rt_in16(long long p){ return inw((uint16_t)p); } uint32_t rt_in32(long long p){ return inl((uint16_t)p); }
void rt_out8(long long p, long long v){ outb((uint16_t)p, (uint8_t)v); } void rt_out16(long long p, long long v){ outw((uint16_t)p, (uint16_t)v); } void rt_out32(long long p, long long v){ outl((uint16_t)p, (uint32_t)v); }
static inline void io_wait(void){ outb(0x80, 0); }

/* ---------------------------------------------------------------- serial (COM1) */
static void ser_init(void){ outb(0x3F9, 0); outb(0x3FB, 0x80); outb(0x3F8, 1); outb(0x3F9, 0); outb(0x3FB, 3); outb(0x3FA, 0xC7); outb(0x3FC, 0x0B); }
static void ser_put(char c){ for(int i = 0; i < 100000 && !(inb(0x3FD) & 0x20); i++) ; outb(0x3F8, (uint8_t)c); }

/* ---------------------------------------------------------------- video: framebuffer, BGA, VGA text */
static uint8_t *fb; static uint32_t fb_w, fb_h, fb_pitch; static int fb_ok;
static uint16_t *vga = (uint16_t *)0xB8000; static int vx, vy;
static int con_fb = 1;                     /* console draws on the framebuffer until the program takes the screen */
static int cx, cy;                         /* console cursor (cells) */
static uint32_t pci_rd(int b, int d, int f, int o){ outl(0xCF8, 0x80000000u | (uint32_t)(b << 16) | (uint32_t)(d << 11) | (uint32_t)(f << 8) | (uint32_t)(o & 0xFC)); return inl(0xCFC); }
static uint32_t bga_base;
static void bga_w(int i, int v){ outw(0x1CE, (uint16_t)i); outw(0x1CF, (uint16_t)v); }
static int bga_find(void){
  for(int b = 0; b < 4; b++) for(int d = 0; d < 32; d++){
    uint32_t id = pci_rd(b, d, 0, 0); if(id == 0xFFFFFFFFu) continue;
    if(id == 0x11111234u || id == 0xBEEF80EEu){ bga_base = pci_rd(b, d, 0, 0x10) & ~0xFu; return bga_base != 0; }
  }
  return 0;
}
static int bga_mode(int w, int h){
  if(!bga_base) return 0; outw(0x1CE, 0); if((inw(0x1CF) & 0xFFF0) != 0xB0C0) return 0;
  bga_w(4, 0); bga_w(1, w); bga_w(2, h); bga_w(3, 32); bga_w(6, w); bga_w(7, h); bga_w(8, 0); bga_w(9, 0); bga_w(4, 0x41);
  fb = (uint8_t *)(uintptr_t)bga_base; fb_w = (uint32_t)w; fb_h = (uint32_t)h; fb_pitch = (uint32_t)w * 4; fb_ok = 1; return 1;
}
static void fb_fill(uint32_t c){ for(uint32_t y = 0; y < fb_h; y++){ uint32_t *r = (uint32_t *)(fb + (size_t)y * fb_pitch); for(uint32_t x = 0; x < fb_w; x++) r[x] = c; } }
static void fb_glyph(uint32_t x, uint32_t y, unsigned ch, uint32_t c, uint32_t bg, int sc){
  if(ch < 0x20 || ch > 0xFF || (ch >= 0x7F && ch < 0xA0)) ch = '?'; const unsigned char *g = NW_FONT[ch - 0x20];
  for(int j = 0; j < 16; j++) for(int i = 0; i < 8; i++){
    uint32_t col = (g[j] & (0x80 >> i)) ? c : bg;
    for(int a = 0; a < sc; a++) for(int b = 0; b < sc; b++){ uint32_t xx = x + (uint32_t)(i * sc + b), yy = y + (uint32_t)(j * sc + a); if(xx < fb_w && yy < fb_h) *(uint32_t *)(fb + (size_t)yy * fb_pitch + xx * 4) = col; }
  }
}
static void con_scroll_fb(void){
  uint32_t rows = fb_h / 16 * 16; memmove(fb, fb + (size_t)16 * fb_pitch, (size_t)(rows - 16) * fb_pitch);
  for(uint32_t y = rows - 16; y < rows; y++){ uint32_t *r = (uint32_t *)(fb + (size_t)y * fb_pitch); for(uint32_t x = 0; x < fb_w; x++) r[x] = 0; }
}
static void con_put(char c){
  if(con_fb && fb_ok){
    uint32_t cols = fb_w / 8, rows = fb_h / 16;
    if(c == '\n'){ cx = 0; cy++; } else if(c == '\r') cx = 0; else if(c == '\b'){ if(cx) cx--; fb_glyph((uint32_t)cx * 8, (uint32_t)cy * 16, ' ', 0, 0, 1); }
    else { if((uint32_t)cx >= cols){ cx = 0; cy++; } if((uint32_t)cy >= rows){ con_scroll_fb(); cy = (int)rows - 1; } fb_glyph((uint32_t)cx * 8, (uint32_t)cy * 16, (unsigned char)c, 0xE0E0E0, 0, 1); cx++; }
    if((uint32_t)cy >= rows){ con_scroll_fb(); cy = (int)rows - 1; }
  } else if(!fb_ok){
    if(c == '\n'){ vx = 0; vy++; } else if(c == '\r') vx = 0; else if(c == '\b'){ if(vx) vx--; vga[vy * 80 + vx] = 0x0720; }
    else { if(vx >= 80){ vx = 0; vy++; } if(vy >= 25){ memmove(vga, vga + 80, 24 * 80 * 2); for(int i = 0; i < 80; i++) vga[24 * 80 + i] = 0x0720; vy = 24; } vga[vy * 80 + vx] = (uint16_t)(0x0700 | (unsigned char)c); vx++; }
    if(vy >= 25){ memmove(vga, vga + 80, 24 * 80 * 2); for(int i = 0; i < 80; i++) vga[24 * 80 + i] = 0x0720; vy = 24; }
  }
}
void rt_putc(char c){ if(c == '\n') ser_put('\r'); ser_put(c); con_put(c); }
static void puts_(const char *s){ while(*s) rt_putc(*s++); }

/* ---------------------------------------------------------------- stop / panic / power */
static void halt_forever(void) __attribute__((noreturn));
static void halt_forever(void){ for(;;) __asm__ volatile("cli; hlt"); }
void rt_poweroff(void) __attribute__((noreturn));
void rt_poweroff(void){ outw(0x604, 0x2000); outw(0xB004, 0x2000); outw(0x4004, 0x3400); outw(0x600, 0x2001); halt_forever(); }
void rt_reset(void) __attribute__((noreturn));
void rt_reset(void){ __asm__ volatile("cli"); for(int i = 0; i < 100000; i++){ if(!(inb(0x64) & 2)) break; } outb(0x64, 0xFE); halt_forever(); }
void rt_stop(void){ puts_("[stop]\n"); rt_poweroff(); }
void rt_panic(const char *m){ __asm__ volatile("cli"); puts_("\nPANIC: "); puts_(m); puts_("\n"); halt_forever(); }
static void hex_(uint64_t v){ char t[19]; t[0] = '0'; t[1] = 'x'; for(int i = 0; i < 16; i++) t[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15]; t[18] = 0; puts_(t); }

/* ---------------------------------------------------------------- heap */
typedef struct HB { size_t size; int free; } HB;
static uintptr_t heap_lo, heap_hi;
static void heap_init(uintptr_t lo, uintptr_t hi){ heap_lo = (lo + 4095) & ~(uintptr_t)4095; heap_hi = hi & ~(uintptr_t)15; HB *b = (HB *)heap_lo; b->size = heap_hi - heap_lo - sizeof(HB); b->free = 1; }
static void *kalloc(size_t n){
  n = (n + 15) & ~(size_t)15; if(!n) n = 16;
  for(uintptr_t p = heap_lo; p + sizeof(HB) <= heap_hi; ){
    HB *b = (HB *)p;
    if(b->free && b->size >= n){
      if(b->size >= n + sizeof(HB) + 16){ HB *r = (HB *)(p + sizeof(HB) + n); r->size = b->size - n - sizeof(HB); r->free = 1; b->size = n; }
      b->free = 0; return (void *)(p + sizeof(HB));
    }
    p += sizeof(HB) + b->size;
  }
  return 0;
}
static void kfree(void *q){
  if(!q) return; HB *b = (HB *)((uintptr_t)q - sizeof(HB)); b->free = 1;
  for(uintptr_t p = heap_lo; p + sizeof(HB) <= heap_hi; ){   /* merge neighbours */
    HB *x = (HB *)p; uintptr_t nx = p + sizeof(HB) + x->size;
    if(x->free && nx + sizeof(HB) <= heap_hi && ((HB *)nx)->free){ x->size += sizeof(HB) + ((HB *)nx)->size; continue; }
    p = nx;
  }
}
long long rt_alloc(long long n){ if(n <= 0) rt_panic("Ram:Alloc: invalid Size"); void *p = kalloc((size_t)n); if(!p) rt_panic("Ram:Alloc: out of memory"); memset(p, 0, (size_t)n); return (long long)(uintptr_t)p; }
void rt_free(long long a){ kfree((void *)(uintptr_t)a); }
void rt_copy(long long d, long long s, long long n){ memmove((void *)(uintptr_t)d, (void *)(uintptr_t)s, (size_t)n); }
double rt_ram_r(long long a, int n){
  volatile void *p = (volatile void *)(uintptr_t)a;
  switch(n){ case 1: return (double)*(volatile uint8_t *)p; case 2: return (double)*(volatile uint16_t *)p; case 4: return (double)*(volatile uint32_t *)p; case 8: return (double)*(volatile uint64_t *)p; }
  rt_panic("Ram: Size must be 1, 2, 4 or 8");
}
void rt_ram_w(long long a, int n, uint64_t v){
  volatile void *p = (volatile void *)(uintptr_t)a;
  switch(n){ case 1: *(volatile uint8_t *)p = (uint8_t)v; return; case 2: *(volatile uint16_t *)p = (uint16_t)v; return; case 4: *(volatile uint32_t *)p = (uint32_t)v; return; case 8: *(volatile uint64_t *)p = v; return; }
  rt_panic("Ram: Size must be 1, 2, 4 or 8");
}

/* ---------------------------------------------------------------- CPU */
void rt_cpu_halt(void){ __asm__ volatile("hlt"); }
uint64_t rt_tick(void){ uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
void rt_cpuid(long long leaf, long long sub, uint32_t r[4]){ __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"((uint32_t)leaf), "c"((uint32_t)sub)); }
const char *rt_vendor(uint32_t r[4]){ static char v[13]; uint32_t w[3] = {r[1], r[3], r[2]}; for(int i = 0; i < 12; i++) v[i] = (char)(w[i / 4] >> (8 * (i % 4))); v[12] = 0; return v; }

/* ---------------------------------------------------------------- interrupts */
typedef struct { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rbx, rdx, rcx, rax, vec, err, rip, cs, rflags, rsp, ss; } Frame;
typedef struct { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, zero; } __attribute__((packed)) Gate;
static Gate idt[256];
static void (*ufn[256])(void); static uint8_t upend[256]; static int uon = 1, upending;
static volatile uint64_t ticks_ms, beep_end;
static uint32_t tperiod[256], tcount[256]; static int ntm;
static void pic_init(void){
  outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait(); outb(0x21, 0x20); io_wait(); outb(0xA1, 0x28); io_wait();
  outb(0x21, 4); io_wait(); outb(0xA1, 2); io_wait(); outb(0x21, 1); io_wait(); outb(0xA1, 1); io_wait(); outb(0x21, 0xF8); outb(0xA1, 0xEF);   /* IRQ0 timer, IRQ1 keyboard, IRQ2 cascade, IRQ12 mouse */
}
static void idt_init(void){
  for(int i = 0; i < 256; i++){ uint64_t a = (uint64_t)(uintptr_t)isr_table[i]; idt[i].lo = (uint16_t)a; idt[i].sel = 8; idt[i].ist = 0; idt[i].attr = 0x8E; idt[i].mid = (uint16_t)(a >> 16); idt[i].hi = (uint32_t)(a >> 32); idt[i].zero = 0; }
  struct { uint16_t l; uint64_t b; } __attribute__((packed)) p = { sizeof idt - 1, (uint64_t)(uintptr_t)idt };
  __asm__ volatile("lidt %0" : : "m"(p));
}
static void pit_init(void){ uint16_t d = 1193; outb(0x43, 0x34); outb(0x40, (uint8_t)d); outb(0x40, (uint8_t)(d >> 8)); }   /* ~1000 Hz */
static void kbd_irq(void); static void mouse_irq(void);
static void call_user(int v){ if(!ufn[v]) return; if(!uon){ upend[v] = 1; upending = 1; return; } ufn[v](); }
/* diagnostics printer: raw port writes only, no calls into the console code, so it works even if the rest is broken */
static void dg_c(char c){ __asm__ volatile("outb %0,%1" : : "a"(c), "Nd"((uint16_t)0x3F8)); for(volatile int w = 0; w < 2000; w++){} }
static void dg_s(const char *s){ while(*s) dg_c(*s++); }
static void dg_x(uint64_t v){ dg_c('0'); dg_c('x'); for(int i = 60; i >= 0; i -= 4) dg_c("0123456789abcdef"[(v >> i) & 15]); }
static volatile int dg_nest;
void isr_dispatch(Frame *f){
  int v = (int)f->vec;
  if(v < 32){
    if(ufn[v]){ ufn[v](); return; }
    dg_nest++;
    if(dg_nest > 2){ dg_s("\n!NEST>2 halt\n"); halt_forever(); }
    dg_s("\nEXC"); dg_c((char)('0' + v / 10)); dg_c((char)('0' + v % 10)); dg_s(" nest="); dg_c((char)('0' + dg_nest));
    dg_s(" rip="); dg_x(f->rip); dg_s(" err="); dg_x(f->err); dg_s(" rsp="); dg_x(f->rsp);
    { uint64_t c; __asm__ volatile("mov %%cr0,%0" : "=r"(c)); dg_s(" cr0="); dg_x(c); __asm__ volatile("mov %%cr4,%0" : "=r"(c)); dg_s(" cr4="); dg_x(c); }
    dg_s("\ncode:"); for(int i = -2; i < 12; i++){ unsigned char b = *(volatile unsigned char *)(uintptr_t)(f->rip + (uint64_t)(int64_t)i); dg_c(' '); dg_c("0123456789abcdef"[b >> 4]); dg_c("0123456789abcdef"[b & 15]); } dg_c('\n');
    if(v == 14){ uint64_t cr2; __asm__ volatile("mov %%cr2,%0" : "=r"(cr2)); dg_s("cr2="); dg_x(cr2); dg_c('\n'); }
    halt_forever();
  }
  if(v == 32){
    ticks_ms++; if(beep_end && ticks_ms >= beep_end){ beep_end = 0; outb(0x61, inb(0x61) & 0xFC); }
    if(ntm) for(int i = 0; i < 256; i++) if(tperiod[i] && ++tcount[i] >= tperiod[i]){ tcount[i] = 0; call_user(i); }
  } else if(v == 33) kbd_irq(); else if(v == 44) mouse_irq();
  if(v >= 32 && v < 48){ if(v >= 40) outb(0xA0, 0x20); outb(0x20, 0x20); }
  if(v != 32) call_user(v);          /* vector 32 is reserved for Irq:Timer (handled above) */
}
void rt_irq_enable(int on){ uon = on; if(on && upending){ upending = 0; for(int i = 0; i < 256; i++) if(upend[i]){ upend[i] = 0; if(ufn[i]) ufn[i](); } } }
void rt_irq_set(long long n, void (*fn)(void)){ if(n < 0 || n > 255) rt_panic("Irq: N must be between 0 and 255"); ufn[n] = fn; if(!fn){ if(tperiod[n]){ tperiod[n] = 0; ntm--; } } }
void rt_irq_raise(long long n){ if(n < 0 || n > 255) rt_panic("Irq: N must be between 0 and 255"); call_user((int)n); }
void rt_irq_timer(long long n, long long ms){
  if(n < 0 || n > 255) rt_panic("Irq: N must be between 0 and 255");
  if(ms <= 0){ if(tperiod[n]){ tperiod[n] = 0; ntm--; } return; }
  if(!tperiod[n]) ntm++; tperiod[n] = (uint32_t)ms; tcount[n] = 0;
}

/* ---------------------------------------------------------------- keyboard + mouse */
double rt_mx, rt_my, rt_mb; char rt_key[16];
typedef struct { char key[16]; int down; } KEv; typedef struct { int kind; int x, y, b; } MEv;
static KEv kq[64]; static volatile int kqh, kqt; static MEv mq[64]; static volatile int mqh, mqt;
static const char *const SC[128] = {0,"Escape","1","2","3","4","5","6","7","8","9","0","-","=","Backspace","Tab","q","w","e","r","t","y","u","i","o","p","[","]","Enter","Control","a","s","d","f","g","h","j","k","l",";","'","`","Shift","\\","z","x","c","v","b","n","m",",",".","/","Shift","*","Alt"," ","CapsLock","F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","NumLock","ScrollLock","Home","ArrowUp","PageUp","-","ArrowLeft","5","ArrowRight","+","End","ArrowDown","PageDown","Insert","Delete",0,0,0,"F11","F12"};
static const char SHF[] = "!@#$%^&*()";
static int shift_, ext_, caps_;
static void (*kbd_hook)(const char *, int);   /* OS mode: F12 = stop the program, Ctrl+Alt+Del = reboot */
static void kpush(const char *k, int down){ if(kbd_hook) kbd_hook(k, down); int n = (kqt + 1) & 63; if(n == kqh) return; int i = 0; while(k[i] && i < 15){ kq[kqt].key[i] = k[i]; i++; } kq[kqt].key[i] = 0; kq[kqt].down = down; __asm__ volatile("" : : : "memory"); kqt = n; }
static void kbd_byte(uint8_t s){
  if(s == 0xE0){ ext_ = 1; return; }
  int down = !(s & 0x80); int code = s & 0x7F; const char *k = code < 128 ? SC[code] : 0;
  if(ext_){
    ext_ = 0;
    switch(code){ case 0x48: k = "ArrowUp"; break; case 0x50: k = "ArrowDown"; break; case 0x4B: k = "ArrowLeft"; break; case 0x4D: k = "ArrowRight"; break;
      case 0x47: k = "Home"; break; case 0x4F: k = "End"; break; case 0x49: k = "PageUp"; break; case 0x51: k = "PageDown"; break; case 0x52: k = "Insert"; break; case 0x53: k = "Delete"; break;
      case 0x1C: k = "Enter"; break; case 0x1D: k = "Control"; break; case 0x38: k = "Alt"; break; case 0x35: k = "/"; break; default: k = 0; }
  }
  if(!k) return;
  if(k[0] == 'S' && k[1] == 'h'){ shift_ = down; kpush("Shift", down); return; }
  if(k[0] == 'C' && k[1] == 'a' && down){ caps_ = !caps_; }
  char t[2] = {k[0], 0};
  if(k[1] == 0){
    if(k[0] >= 'a' && k[0] <= 'z'){ if(shift_ ^ caps_) t[0] = (char)(k[0] - 32); }
    else if(shift_){
      if(k[0] >= '1' && k[0] <= '0' + 9) t[0] = SHF[k[0] - '1']; else if(k[0] == '0') t[0] = ')';
      else switch(k[0]){ case '-': t[0] = '_'; break; case '=': t[0] = '+'; break; case '[': t[0] = '{'; break; case ']': t[0] = '}'; break; case ';': t[0] = ':'; break; case '\'': t[0] = '"'; break; case '`': t[0] = '~'; break; case '\\': t[0] = '|'; break; case ',': t[0] = '<'; break; case '.': t[0] = '>'; break; case '/': t[0] = '?'; break; }
    }
    kpush(t, down);
  } else kpush(k, down);
}
static int m_state, m_b0, m_dx; static int mdirty_x, mdirty_y;
static void mpush(int kind, int b){ int n = (mqt + 1) & 63; if(n == mqh) return; mq[mqt].kind = kind; mq[mqt].x = (int)rt_mx; mq[mqt].y = (int)rt_my; mq[mqt].b = b; __asm__ volatile("" : : : "memory"); mqt = n; }
static int cvw = 0, cvh = 0;
static void mouse_byte(uint8_t d){
  { static uint64_t last; if(m_state && ticks_ms - last > 40) m_state = 0; last = ticks_ms; }   /* lost byte: resynchronise on the next packet */
  if(m_state == 0){ if(!(d & 8) || (d & 0xC0)) return; m_b0 = d; m_state = 1; return; }
  if(m_state == 1){ m_dx = (int8_t)d; m_state = 2; return; }
  m_state = 0; int dy = (int8_t)d; int dx = m_dx; if(m_b0 & 0x40) dx = 0; if(m_b0 & 0x80) dy = 0;
  int ox = (int)rt_mx, oy = (int)rt_my; int w = cvw ? cvw : (int)fb_w, h = cvh ? cvh : (int)fb_h;
  rt_mx += dx; rt_my -= dy; if(rt_mx < 0) rt_mx = 0; if(rt_my < 0) rt_my = 0; if(rt_mx > w - 1) rt_mx = w - 1; if(rt_my > h - 1) rt_my = h - 1;
  if((int)rt_mx != ox || (int)rt_my != oy) mpush(0, 0);
  static int pb; int nb = m_b0 & 7; if(nb != pb){ for(int k = 0; k < 3; k++){ int bit = 1 << k; if((nb ^ pb) & bit) mpush((nb & bit) ? 1 : 2, k == 0 ? 1 : k == 1 ? 2 : 3); } pb = nb; }   /* b: 1 left, 2 right, 3 middle (on release too) */
  (void)mdirty_x; (void)mdirty_y;
}
/* both IRQ 1 and IRQ 12 read the same controller: take every pending byte and route it by the "aux" status bit (a mouse byte read by the
   keyboard handler, or the reverse, was what made the pointer jump) */
static void ps2_drain(void){
  for(int n = 0; n < 32; n++){ uint8_t st = inb(0x64); if(!(st & 1)) break; uint8_t b = inb(0x60); if(st & 0x20) mouse_byte(b); else kbd_byte(b); }
}
static void kbd_irq(void){ ps2_drain(); }
static void mouse_irq(void){ ps2_drain(); }
static void kbc_wait_w(void){ for(int i = 0; i < 100000 && (inb(0x64) & 2); i++) ; }
static void kbc_wait_r(void){ for(int i = 0; i < 100000 && !(inb(0x64) & 1); i++) ; }
static void mouse_cmd(uint8_t c){ kbc_wait_w(); outb(0x64, 0xD4); kbc_wait_w(); outb(0x60, c); kbc_wait_r(); (void)inb(0x60); }
static void ps2_init(void){
  kbc_wait_w(); outb(0x64, 0xA8); kbc_wait_w(); outb(0x64, 0x20); kbc_wait_r(); uint8_t cfg = inb(0x60); cfg |= 3; cfg &= (uint8_t)~0x10; cfg &= (uint8_t)~0x20;
  kbc_wait_w(); outb(0x64, 0x60); kbc_wait_w(); outb(0x60, cfg);
  mouse_cmd(0xF6); mouse_cmd(0xF3); mouse_cmd(100); mouse_cmd(0xE8); mouse_cmd(2); mouse_cmd(0xE6); mouse_cmd(0xF4);
  while(inb(0x64) & 1) (void)inb(0x60);
}
static char kdn[16][16]; static int kdc;
double rt_keydown(const char *n){ for(int i = 0; i < kdc; i++) if(rt_streq(kdn[i], n)) return 1; return 0; }
static void kd_set(const char *n, int down){
  for(int i = 0; i < kdc; i++) if(rt_streq(kdn[i], n)){ if(!down){ kdn[i][0] = kdn[kdc - 1][0]; rt_scpy(kdn[i], 16, kdn[kdc - 1]); kdc--; } return; }
  if(down && kdc < 16) rt_scpy(kdn[kdc++], 16, n);
}

/* ---------------------------------------------------------------- event handlers */
typedef struct { int mode; void (*fn)(void); } EH;
static EH keh[16], meh[16]; static int nk, nm_;
typedef struct { uint32_t every; uint64_t next; void (*fn)(void); } TH; static TH th[16]; static int nt;
static int mode_of(const char *s, int mouse){ if(!s[0]) return 0; char c = (char)(s[0] | 32); if(mouse) return c == 'm' ? 1 : c == 'd' ? 2 : 3; return c == 'd' ? 2 : 3; }
void rt_on_key(const char *sub, void (*fn)(void)){ if(nk < 16){ keh[nk].mode = mode_of(sub, 0); keh[nk++].fn = fn; } }
void rt_on_mouse(const char *sub, void (*fn)(void)){ if(nm_ < 16){ meh[nm_].mode = mode_of(sub, 1); meh[nm_++].fn = fn; } }
void rt_on_timer(long long ms, void (*fn)(void)){ if(nt < 16){ th[nt].every = (uint32_t)(ms < 10 ? 10 : ms); th[nt].next = ticks_ms + th[nt].every; th[nt++].fn = fn; } }
static void canvas_flush(void);
static int poll_busy;
static void rt_poll(void){
  if(poll_busy) return; poll_busy = 1;
  if(upending && uon) rt_irq_enable(1);
  while(kqh != kqt){
    KEv e = kq[kqh]; kqh = (kqh + 1) & 63; kd_set(e.key, e.down);
    rt_scpy(rt_key, 16, e.key);
    for(int i = 0; i < nk; i++) if(keh[i].mode == 0 || keh[i].mode == (e.down ? 2 : 3)) keh[i].fn();
  }
  while(mqh != mqt){
    MEv e = mq[mqh]; mqh = (mqh + 1) & 63; rt_mx = e.x; rt_my = e.y; if(e.kind == 1) rt_mb = e.b; else if(e.kind == 2) rt_mb = 0;
    for(int i = 0; i < nm_; i++) if(meh[i].mode == 0 || meh[i].mode == e.kind + 1) meh[i].fn();
  }
  for(int i = 0; i < nt; i++) if(ticks_ms >= th[i].next){ th[i].next = ticks_ms + th[i].every; th[i].fn(); }
  canvas_flush(); poll_busy = 0;
}
void rt_idle(void){ rt_poll(); __asm__ volatile("hlt"); }
void rt_wait_ms(double ms){ uint64_t end = ticks_ms + (ms > 0 ? (uint64_t)ms : 0); do { rt_poll(); __asm__ volatile("hlt"); } while(ticks_ms < end); }
void rt_wait_key(void){ int h = kqh; (void)h; for(;;){ while(kqh != kqt){ KEv e = kq[kqh]; kqh = (kqh + 1) & 63; kd_set(e.key, e.down); if(e.down && e.key[0] != 'S' && e.key[0] != 'C' && e.key[0] != 'A') return; } rt_poll(); __asm__ volatile("hlt"); } }
void rt_sound(double f, double ms){
  if(f >= 20){ uint32_t d = (uint32_t)(1193180.0 / f); outb(0x43, 0xB6); outb(0x42, (uint8_t)d); outb(0x42, (uint8_t)(d >> 8)); outb(0x61, inb(0x61) | 3); }
  rt_wait_ms(ms); outb(0x61, inb(0x61) & 0xFC);
}

/* ---------------------------------------------------------------- canvas (Screen:*) */
static uint32_t *bb; static int bw, bh, bdirty;
void rt_res(long long w, long long h){
  if(w < 8) w = 8; if(h < 8) h = 8; if(w > 4096 || h > 2400) rt_panic("Screen:Resolution is too large");
  if(!fb_ok || !bga_base || fb_w != (uint32_t)w || fb_h != (uint32_t)h){ if(bga_base && (fb_w != (uint32_t)w || fb_h != (uint32_t)h)) bga_mode((int)w, (int)h); }
  if(!fb_ok) return;
  if(bb) kfree(bb);
  bb = kalloc((size_t)w * (size_t)h * 4); if(!bb) rt_panic("Screen:Resolution: out of memory");
  memset(bb, 0, (size_t)w * (size_t)h * 4); bw = (int)w; bh = (int)h; cvw = bw; cvh = bh; con_fb = 0; bdirty = 1; rt_mx = bw / 2; rt_my = bh / 2;
  if(fb_w != (uint32_t)w || fb_h != (uint32_t)h) fb_fill(0);
}
static void canvas_flush(void){
  if(!bdirty || !bb || !fb_ok) return; bdirty = 0;
  uint32_t k = fb_w / (uint32_t)bw; uint32_t k2 = fb_h / (uint32_t)bh; if(k2 < k) k = k2; if(k < 1) k = 1;
  uint32_t ox = (fb_w > (uint32_t)bw * k) ? (fb_w - (uint32_t)bw * k) / 2 : 0, oy = (fb_h > (uint32_t)bh * k) ? (fb_h - (uint32_t)bh * k) / 2 : 0;
  for(int y = 0; y < bh; y++){
    uint32_t py = oy + (uint32_t)y * k; if(py >= fb_h) break;
    uint32_t *row = (uint32_t *)(fb + (size_t)py * fb_pitch) + ox;
    if(k == 1){ memcpy(row, bb + (size_t)y * (size_t)bw, (size_t)bw * 4); continue; }
    for(int x = 0; x < bw; x++){ uint32_t c = bb[(size_t)y * (size_t)bw + (size_t)x]; for(uint32_t i = 0; i < k && ox + (uint32_t)x * k + i < fb_w; i++) row[(uint32_t)x * k + i] = c; }
    for(uint32_t j = 1; j < k && py + j < fb_h; j++) memcpy((uint8_t *)row + (size_t)j * fb_pitch, row, (size_t)bw * k * 4 > (size_t)(fb_w - ox) * 4 ? (size_t)(fb_w - ox) * 4 : (size_t)bw * k * 4);
  }
}
void rt_present(void){ bdirty = 1; canvas_flush(); }
void rt_clear(uint32_t c){ if(!bb) return; for(long long i = 0; i < (long long)bw * bh; i++) bb[i] = c; bdirty = 1; }
void rt_pixel(long long x, long long y, uint32_t c){ if(bb && x >= 0 && y >= 0 && x < bw && y < bh){ bb[(size_t)y * (size_t)bw + (size_t)x] = c; bdirty = 1; } }
void rt_rect(long long x, long long y, long long w, long long h, uint32_t c, int line){
  if(line){ rt_line(x, y, x + w - 1, y, c); rt_line(x, y + h - 1, x + w - 1, y + h - 1, c); rt_line(x, y, x, y + h - 1, c); rt_line(x + w - 1, y, x + w - 1, y + h - 1, c); return; }
  if(!bb) return; long long x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = x + w > bw ? bw : x + w, y1 = y + h > bh ? bh : y + h;
  for(long long j = y0; j < y1; j++) for(long long i = x0; i < x1; i++) bb[(size_t)j * (size_t)bw + (size_t)i] = c;
  bdirty = 1;
}
void rt_line(long long x0, long long y0, long long x1, long long y1, uint32_t c){
  long long dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0, sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
  for(;;){ rt_pixel(x0, y0, c); if(x0 == x1 && y0 == y1) break; long long e2 = 2 * e; if(e2 >= dy){ e += dy; x0 += sx; } if(e2 <= dx){ e += dx; y0 += sy; } }
}
void rt_circle(long long x, long long y, long long r, uint32_t c, int fill){
  if(r < 0) return; for(long long j = -r; j <= r; j++) for(long long i = -r; i <= r; i++){ long long d = i * i + j * j; if(fill ? d <= r * r : (d <= r * r && d > (r - 1) * (r - 1))) rt_pixel(x + i, y + j, c); }
}
void rt_text(long long x, long long y, const char *s, uint32_t c, long long size){
  if(!bb) return; int sc = (int)((size + 4) / 8); if(sc < 1) sc = 1;
  for(; *s; s++, x += 8 * sc){
    unsigned ch = (unsigned char)*s; if(ch == ' ') continue; if(ch < 0x20 || (ch >= 0x7F && ch < 0xA0)) ch = '?'; const unsigned char *g = NW_FONT[ch - 0x20];
    for(int j = 0; j < 16; j++) for(int i = 0; i < 8; i++) if(g[j] & (0x80 >> i)) for(int a = 0; a < sc; a++) for(int b = 0; b < sc; b++) rt_pixel(x + i * sc + b, y + j * sc + a, c);
  }
}

/* ---------------------------------------------------------------- start */
void kmain(uint32_t mbi, uint32_t magic){
  ser_init(); ser_put('A');
  {   /* make sure SSE/x87 are usable (EM=0, TS=0, MP=1, NE=1, OSFXSR, OSXMMEXCPT) - writing the registers again here also refreshes the CPU's cached mode flags */
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0)); cr0 = (cr0 & ~(uint64_t)0xC) | 0x22; __asm__ volatile("mov %0,%%cr0" : : "r"(cr0));
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4)); cr4 |= 0x600; __asm__ volatile("mov %0,%%cr4" : : "r"(cr4));
    __asm__ volatile("fninit");
  }
  ser_put('G');
  __asm__ volatile("pxor %%xmm0,%%xmm0" : : : "xmm0"); ser_put('S');
  { volatile double dd = 1.5; dd = dd * 2.0; if(dd == 3.0) ser_put('T'); }
  uintptr_t hi = 64u << 20;
  const uint32_t *mb = (const uint32_t *)(uintptr_t)mbi;
  if(magic == 0x2BADB002u && mb){
    if(mb[0] & 1) hi = ((uintptr_t)1 << 20) + (uintptr_t)mb[2] * 1024;
    if(hi > ((uintptr_t)3 << 30)) hi = (uintptr_t)3 << 30;
    if(mb[0] & (1u << 12)){   /* framebuffer info */
      uint64_t addr = *(const uint64_t *)(uintptr_t)(mbi + 88); uint32_t pitch = mb[24], w = mb[25], h = mb[26]; uint8_t bpp = *(const uint8_t *)(uintptr_t)(mbi + 108), type = *(const uint8_t *)(uintptr_t)(mbi + 109);
      if(type == 1 && bpp == 32 && addr){ fb = (uint8_t *)(uintptr_t)addr; fb_w = w; fb_h = h; fb_pitch = pitch; fb_ok = 1; }
    }
  }
  if(hi > ((uintptr_t)8 << 20)) hi -= (uintptr_t)2 << 20;     /* QEMU/firmware keep tables at the very top of RAM */
  heap_init((uintptr_t)_end, hi); ser_put('B');
  if(bga_find()){ if(!fb_ok) bga_mode(1024, 768); }
  ser_put('C'); if(fb_ok) fb_fill(0); ser_put('D');
  pic_init(); pit_init(); ps2_init(); ser_put('E');
  __asm__ volatile("sti"); ser_put('F'); puts_("\n");
  log_main();
  for(;;){ rt_idle(); if(!nk && !nm_ && !nt && !ntm && !bb){ puts_("[end]\n"); rt_poweroff(); } }
}

#ifdef OS_MODE
#include "os_kernel.c"
#endif
