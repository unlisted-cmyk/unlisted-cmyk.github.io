/* os_kernel.c - OS mode: this machine runs the REAL Log interpreter (logl.c) on top of libk (a small C library), with windows, an editor and games.
   It is #included at the end of rt_kernel.c (build_os.sh passes -DOS_MODE), so it can use the kernel's own statics (framebuffer, key / mouse queues).
   The supervisor below runs one program at a time: the launcher (/apps/desktop.log+) writes the name of the program the user chose to /run/next and
   ends; the supervisor then runs that program with a fresh interpreter (its data is restored from a snapshot) and goes back to the launcher. */
#include "libk/lk.h"
#include <string.h>

extern char __ld_start[], __ld_end[], __lb_start[], __lb_end[];     /* the interpreter's .data / .bss (linker script) */
extern const char _initfs_start[], _initfs_end[];
int logl_bare_main(int argc, char **argv);

/* ---- HAL for libk ---- */
void hal_write(int fd, const char *s, size_t n){ (void)fd; for(size_t i = 0; i < n; i++) rt_putc(s[i]); }
static int hk_pop_text(void){      /* a typed character for programs that read the console */
  while(kqh != kqt){ KEv e = kq[kqh]; kqh = (kqh + 1) & 63; if(!e.down) continue;
    if(!e.key[1]) return (unsigned char)e.key[0]; if(!strcmp(e.key, "Enter")) return '\n'; if(!strcmp(e.key, "Backspace")) return 8; if(!strcmp(e.key, "Tab")) return '\t'; }
  return -1;
}
int hal_getc(void){ return hk_pop_text(); }
uint64_t hal_now_us(void){ return ticks_ms * 1000u; }
static int cmos(int r){ outb(0x70, (uint8_t)r); return inb(0x71); }
static int bcd(int v, int b){ return b ? v : (v & 15) + (v >> 4) * 10; }
long long hal_wall_s(void){
  for(int i = 0; i < 100000 && (cmos(0x0A) & 0x80); i++) ;
  int sec = cmos(0), min = cmos(2), hr = cmos(4), day = cmos(7), mon = cmos(8), yr = cmos(9), rb = cmos(0x0B) & 4; int pm = hr & 0x80; hr &= 0x7F;
  sec = bcd(sec, rb); min = bcd(min, rb); hr = bcd(hr, rb); day = bcd(day, rb); mon = bcd(mon, rb); yr = bcd(yr, rb) + 2000; if(!(cmos(0x0B) & 2) && pm) hr = (hr + 12) % 24;
  if(mon < 1 || mon > 12 || day < 1) return 1700000000LL;
  long long y = yr - (mon <= 2); long long era = y / 400, yoe = y - era * 400, doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + day - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return ((era * 146097 + doe - 719468) * 86400) + hr * 3600 + min * 60 + sec;
}
void hal_idle(void){ __asm__ volatile("sti; hlt"); }
void hal_irq_on(void){ __asm__ volatile("sti"); }
void hal_poweroff(void){ rt_poweroff(); }
void hal_reboot(void){ rt_reset(); }
void hal_heap(void **b, size_t *n){ *b = (void *)heap_lo; *n = heap_hi - heap_lo; }
const void *hal_initfs(size_t *n){ if(n) *n = (size_t)(_initfs_end - _initfs_start); return _initfs_start; }

/* ---- screen / keyboard / mouse for the interpreter's NB_BARE backend ---- */
static uint32_t *sh; static size_t sh_n; static int sh_valid, cur_x = -100, cur_y = -100, cur_on;
int hal_screen(int *w, int *h){
  if(!fb_ok) return 0; *w = (int)fb_w; *h = (int)fb_h; con_fb = 0; cvw = (int)fb_w; cvh = (int)fb_h; rt_mx = fb_w / 2; rt_my = fb_h / 2; kqh = kqt; mqh = mqt; sh_valid = 0; cur_on = 0; return 1;
}
void hal_screen_release(void){ cur_on = 0; sh_valid = 0; cvw = cvh = 0; con_fb = 1; cx = cy = 0; fb_fill(0); }
/* Presenting: only the pixels that changed since the last frame are written to the framebuffer (a virtual machine has to re-send everything that is written),
   and the mouse cursor is drawn here, straight on the screen, so it follows the mouse at once even when the interpreter is busy drawing. */
#define CUR_W 8
#define CUR_H 14
static void cur_draw(int x, int y){
  for(int r = 0; r < CUR_H; r++){ int yy = y + r; if(yy < 0 || yy >= (int)fb_h) continue; uint32_t *row = (uint32_t *)(fb + (size_t)yy * fb_pitch); int wl = r / 2 + 1 > 8 ? 8 : r / 2 + 1;
    for(int k = 0; k < wl; k++){ int xx = x + k; if(xx >= 0 && xx < (int)fb_w) row[xx] = 0xFFFFFF; } if(x >= 0 && x < (int)fb_w) row[x] = 0; }
}
static void cur_restore(int x, int y){
  if(!sh_valid) return; for(int r = 0; r < CUR_H; r++){ int yy = y + r; if(yy < 0 || yy >= (int)fb_h) continue; for(int k = 0; k < CUR_W; k++){ int xx = x + k; if(xx >= 0 && xx < (int)fb_w) ((uint32_t *)(fb + (size_t)yy * fb_pitch))[xx] = sh[(size_t)yy * fb_w + (size_t)xx]; } }
}
void hal_cursor(int x, int y){ if(!fb_ok) return; if(cur_on) cur_restore(cur_x, cur_y); cur_x = x; cur_y = y; cur_on = 1; cur_draw(x, y); }
void hal_present(const uint32_t *px, int w, int h){
  if(!fb_ok) return; int cw = w < (int)fb_w ? w : (int)fb_w, ch = h < (int)fb_h ? h : (int)fb_h;
  size_t need = (size_t)fb_w * fb_h; if(sh_n < need){ sh = lk_pmalloc(need * 4); sh_n = sh ? need : 0; sh_valid = 0; } if(!sh){ for(int y = 0; y < ch; y++) memcpy(fb + (size_t)y * fb_pitch, px + (size_t)y * (size_t)w, (size_t)cw * 4); return; }
  for(int y = 0; y < ch; y++){
    const uint32_t *src = px + (size_t)y * (size_t)w; uint32_t *old = sh + (size_t)y * fb_w; int a = 0, b = cw - 1;
    if(sh_valid){ while(a <= b && src[a] == old[a]) a++; while(b >= a && src[b] == old[b]) b--; if(a > b) continue; }
    memcpy(old + a, src + a, (size_t)(b - a + 1) * 4); memcpy(fb + (size_t)y * fb_pitch + (size_t)a * 4, src + a, (size_t)(b - a + 1) * 4);
  }
  sh_valid = 1; if(cur_on) cur_draw(cur_x, cur_y);
}
int hal_key_pop(char *k, int *down){ if(kqh == kqt) return 0; KEv e = kq[kqh]; kqh = (kqh + 1) & 63; memcpy(k, e.key, 16); *down = e.down; return 1; }
int hal_mouse_pop(int *kind, int *x, int *y, int *b){ if(mqh == mqt) return 0; MEv e = mq[mqh]; mqh = (mqh + 1) & 63; *kind = e.kind; *x = e.x; *y = e.y; *b = e.b; return 1; }
void hal_beep(double f, double ms){
  if(f < 20 || f > 20000){ return; } uint32_t d = (uint32_t)(1193180.0 / f); outb(0x43, 0xB6); outb(0x42, (uint8_t)d); outb(0x42, (uint8_t)(d >> 8)); outb(0x61, inb(0x61) | 3);
  beep_end = ticks_ms + (uint64_t)(ms < 1 ? 1 : ms);
}


/* ---- disk: ATA PIO (the legacy IDE ports: QEMU "pc" machine, VirtualBox IDE, UTM with an IDE drive on the i440FX machine) ---- */
static uint16_t ata_base, ata_ctl; static int ata_drv; static uint64_t ata_n;
static int ata_wait(uint16_t base, int drq){
  for(long i = 0; i < 4000000; i++){ uint8_t st = inb(base + 7); if(st == 0xFF) return -1; if(!(st & 0x80)){ if(st & 0x21) return -1; if(!drq || (st & 8)) return 0; } }
  return -1;
}
static void ata_delay(uint16_t ctl){ for(int i = 0; i < 4; i++) inb(ctl); }
static int ata_probe(uint16_t base, uint16_t ctl, int drv){
  outb(ctl, 2); outb(base + 6, (uint8_t)(0xA0 | (drv << 4))); ata_delay(ctl); if(inb(base + 7) == 0xFF) return 0;
  outb(base + 2, 0); outb(base + 3, 0); outb(base + 4, 0); outb(base + 5, 0); outb(base + 7, 0xEC); ata_delay(ctl);
  if(inb(base + 7) == 0) return 0;
  for(long i = 0; i < 4000000 && (inb(base + 7) & 0x80); i++) ;
  if(inb(base + 4) || inb(base + 5)) return 0;               /* ATAPI (CD-ROM) or SATA signature: not a plain disk */
  if(ata_wait(base, 1)) return 0;
  uint16_t id[256]; for(int i = 0; i < 256; i++) id[i] = inw(base); uint64_t n = (uint64_t)id[60] | ((uint64_t)id[61] << 16); if(n < 64) return 0;
  ata_base = base; ata_ctl = ctl; ata_drv = drv; ata_n = n; return 1;
}
int hal_disk_open(uint64_t *sectors){
  static const struct { uint16_t b, c; int d; } cand[4] = { {0x1F0, 0x3F6, 0}, {0x1F0, 0x3F6, 1}, {0x170, 0x376, 0}, {0x170, 0x376, 1} };
  for(int i = 0; i < 4; i++) if(ata_probe(cand[i].b, cand[i].c, cand[i].d)){ *sectors = ata_n; return 1; }
  return 0;
}
int hal_disk_rw(int wr, uint64_t lba, unsigned n, void *buf){
  uint16_t *p = buf; if(lba + n > ata_n) return -1;
  while(n){
    unsigned c = n > 64 ? 64 : n;
    outb(ata_base + 6, (uint8_t)(0xE0 | (ata_drv << 4) | ((lba >> 24) & 15))); outb(ata_base + 2, (uint8_t)c);
    outb(ata_base + 3, (uint8_t)lba); outb(ata_base + 4, (uint8_t)(lba >> 8)); outb(ata_base + 5, (uint8_t)(lba >> 16)); outb(ata_base + 7, wr ? 0x30 : 0x20); ata_delay(ata_ctl);
    for(unsigned s = 0; s < c; s++){
      if(ata_wait(ata_base, 1)) return -1;
      if(wr) for(int i = 0; i < 256; i++) outw(ata_base, *p++); else for(int i = 0; i < 256; i++) *p++ = inw(ata_base);
    }
    if(wr){ outb(ata_base + 7, 0xE7); if(ata_wait(ata_base, 0)) return -1; }
    n -= c; lba += c;
  }
  return 0;
}

/* ---- hooks: F12 stops the running program, Ctrl+Alt+Del reboots ---- */
static int hk_ctrl, hk_alt;
static void os_key_hook(const char *k, int down){
  if(!strcmp(k, "Control")) hk_ctrl = down; else if(!strcmp(k, "Alt")) hk_alt = down;
  else if(down && !strcmp(k, "F12")) libk_abort_request();
  else if(down && !strcmp(k, "Delete") && hk_ctrl && hk_alt) rt_reset();
}

/* ---- the supervisor ---- */
typedef struct { int argc; char **argv; } RunArgs;
static int run_entry(void *p){ RunArgs *a = p; return logl_bare_main(a->argc, a->argv); }
static char *ld_backup; static size_t ld_n;
static int run_program(const char *path){
  memcpy(__ld_start, ld_backup, ld_n); memset(__lb_start, 0, (size_t)(__lb_end - __lb_start));     /* the interpreter starts from its pristine state every time */
  char *argv[] = { "logl", "--allow-all", "--window=native", "--kiosk", "--root", "/", (char *)path, 0 };
  RunArgs a = { 7, argv };
  return libk_run(run_entry, &a, (size_t)24 << 20);
}
static void show(const char *msg){ con_fb = 1; puts_(msg); }
void log_main(void){
  kbd_hook = os_key_hook;
  libk_init(); { size_t n; const void *t = hal_initfs(&n); if(t && n) libk_fs_load_tar(t, n); }
  ld_n = (size_t)(__ld_end - __ld_start); ld_backup = lk_pmalloc(ld_n + 16); if(!ld_backup) rt_panic("no memory for the snapshot"); memcpy(ld_backup, __ld_start, ld_n);
  puts_("Log OS: running the Log interpreter\n");
  { int r = libk_store_mount(); const char *m = r == 0 ? "Disco: tus archivos de mis/ se guardan y sobreviven al apagar." : r == -2 ? "Disco: tiene datos de otro sistema, NO se toca (usa un disco nuevo y vacio)." : "Sin disco: lo que guardes se pierde al apagar (agrega un disco IDE vacio a la VM).";
    libk_fs_put("/run/disk", m, strlen(m)); puts_("[disk] "); puts_(m); puts_("\n"); }
  const char *home = "/apps/desktop.log+"; int fails = 0;
  for(;;){
    size_t n = 0; const char *next = (const char *)libk_fs_get("/run/next", &n); char path[256]; path[0] = 0;
    if(next && n && n < 255){ memcpy(path, next, n); path[n] = 0; for(size_t i = 0; i < n; i++) if(path[i] == '\n' || path[i] == '\r') path[i] = 0; libk_fs_put("/run/next", "", 0); }
    int is_home = !path[0];
    int rc = run_program(is_home ? home : path);
    puts_("[exit "); { char t[16]; int v = rc < 0 ? -rc : rc, i = 15; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while(v); if(rc < 0) t[--i] = '-'; puts_(t + i); } puts_("]\n");
    if(rc == 100){ puts_("[poweroff]\n"); rt_poweroff(); }
    if(is_home){ size_t m = 0; const char *nx = (const char *)libk_fs_get("/run/next", &m); if(!(nx && m)){ if(++fails >= 3){ show("The launcher ended; nothing else to run. Powering off.\n"); rt_poweroff(); } } else fails = 0; }
  }
}
