/* HAL for a Linux test host: lets the whole libk + the real interpreter run as an ordinary static program with no libc at all (raw system calls).
   Used only by tests/ci (os/bare/libk/test_host.sh).  The files of ./tests are copied into the RAM file system first. */
#include "lk.h"
#include <string.h>
#include <stdlib.h>

static long sc(long n, long a, long b, long c, long d, long e, long f){ long r; register long r10 __asm__("r10") = d; register long r8 __asm__("r8") = e; register long r9 __asm__("r9") = f;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory"); return r; }
void hal_write(int fd, const char *s, size_t n){ while(n){ long r = sc(1, fd, (long)s, (long)n, 0, 0, 0); if(r <= 0) return; s += r; n -= (size_t)r; } }
int hal_getc(void){ static int eof; if(eof) return -2; unsigned char c; long r = sc(0, 0, (long)&c, 1, 0, 0, 0); if(r == 1) return c; eof = 1; return -2; }
uint64_t hal_now_us(void){ long ts[2]; sc(228, 1, (long)ts, 0, 0, 0, 0); return (uint64_t)ts[0] * 1000000u + (uint64_t)ts[1] / 1000; }
long long hal_wall_s(void){ long ts[2]; sc(228, 0, (long)ts, 0, 0, 0, 0); return ts[0]; }
void hal_idle(void){ long ts[2] = {0, 300000}; sc(35, (long)ts, 0, 0, 0, 0, 0); }
void hal_poweroff(void){ sc(231, 0, 0, 0, 0, 0, 0); for(;;); }
void hal_reboot(void){ sc(231, 0, 0, 0, 0, 0, 0); for(;;); }
void hal_heap(void **b, size_t *n){ size_t sz = (size_t)768 << 20; void *p = (void *)sc(9, 0, (long)sz, 3, 0x22, -1, 0); *b = p; *n = sz; }
const void *hal_initfs(size_t *n){ if(n) *n = 0; return NULL; }
static long disk_fd = -1;
int hal_disk_open(uint64_t *sectors){ const char *p = getenv("LIBK_DISK"); if(!p || !*p) return 0; disk_fd = sc(2, (long)p, 2, 0, 0, 0, 0); if(disk_fd < 0) return 0; long sz = sc(8, disk_fd, 0, 2, 0, 0, 0); if(sz < 0) return 0; *sectors = (uint64_t)sz / 512; return 1; }
int hal_disk_rw(int w, uint64_t lba, unsigned n, void *buf){ long r = sc(w ? 18 : 17, disk_fd, (long)buf, (long)n * 512, (long)(lba * 512), 0, 0); return r == (long)n * 512 ? 0 : -1; }

/* copy a host directory tree into the RAM file system */
struct dent { unsigned long ino, off; unsigned short reclen; unsigned char type; char name[]; };
static void load_tree(const char *dir, int depth){
  long fd = sc(2, (long)dir, 0x10000, 0, 0, 0, 0); if(fd < 0) return; char buf[4096];
  for(;;){ long n = sc(217, fd, (long)buf, sizeof buf, 0, 0, 0); if(n <= 0) break;
    for(long o = 0; o < n;){ struct { unsigned long ino; long off; unsigned short reclen; unsigned char type; char name[1]; } *d = (void *)(buf + o); o += d->reclen;
      if(d->name[0] == '.' && (!d->name[1] || (d->name[1] == '.' && !d->name[2]))) continue;
      char path[1024]; size_t l = strlen(dir); memcpy(path, dir, l); path[l++] = '/'; strcpy(path + l, d->name);
      if(d->type == 4){ if(depth < 4) load_tree(path, depth + 1); continue; }
      long f = sc(2, (long)path, 0, 0, 0, 0, 0); if(f < 0) continue; long sz = sc(8, f, 0, 2, 0, 0, 0); sc(8, f, 0, 0, 0, 0, 0);
      if(sz < 0 || sz > (long)64 << 20){ sc(3, f, 0, 0, 0, 0, 0); continue; }
      char *data = malloc((size_t)sz + 1); long got = 0; while(got < sz){ long r = sc(0, f, (long)(data + got), sz - got, 0, 0, 0); if(r <= 0) break; got += r; } sc(3, f, 0, 0, 0, 0, 0);
      libk_fs_put(path, data, (size_t)got); free(data); } }
  sc(3, fd, 0, 0, 0, 0, 0);
}
static void dump_file(const char *rel){ size_t n; const void *d = libk_fs_get(rel, &n); if(!d) return; long f = sc(2, (long)rel, 0x241, 0644, 0, 0, 0); if(f < 0) return; hal_write((int)f, d, n); sc(3, f, 0, 0, 0, 0, 0); }

int logl_bare_main(int argc, char **argv);
typedef struct { int argc; char **argv; } A;
static int entry(void *p){ A *a = p; return logl_bare_main(a->argc, a->argv); }
void hosted_start(long *sp){
  int argc = (int)sp[0]; char **argv = (char **)(sp + 1); char **envp = argv + argc + 1;
  libk_init(); for(char **e = envp; *e; e++){ char *eq = strchr(*e, '='); if(eq){ char k[128]; size_t kl = (size_t)(eq - *e); if(kl < sizeof k){ memcpy(k, *e, kl); k[kl] = 0; libk_setenv(k, eq + 1); } } }
  load_tree("tests", 0); load_tree("docs", 0);
  if(getenv("LIBK_DISK")){ int mr = libk_store_mount(); if(mr) hal_write(1, "[disk] mount failed\n", 20); }
#ifdef LIBK_MULTI   /* test of the OS supervisor's logic: run every program of the command line in turn, restoring the interpreter's data between runs */
  extern char __start_logl_data[], __stop_logl_data[], __start_logl_bss[], __stop_logl_bss[];
  size_t dn = (size_t)(__stop_logl_data - __start_logl_data); char *bk = lk_pmalloc(dn + 16); memcpy(bk, __start_logl_data, dn); int rc = 0;
  for(int i = 1; i < argc; i++){
    memcpy(__start_logl_data, bk, dn); memset(__start_logl_bss, 0, (size_t)(__stop_logl_bss - __start_logl_bss));
    char *av[] = { "logl", "--plain", "--no-wait", "--no-window", argv[i], 0 }; A a = {5, av}; rc = libk_run(entry, &a, (size_t)16 << 20);
    hal_write(1, "[rc=", 4); char t[8]; t[0] = (char)('0' + rc / 100 % 10); t[1] = (char)('0' + rc / 10 % 10); t[2] = (char)('0' + rc % 10); hal_write(1, t, 3); hal_write(1, "]\n", 2);
  }
#else
  A a = {argc, argv}; int rc = libk_run(entry, &a, (size_t)16 << 20);
#endif
  dump_file("tests/.native_shot.png"); const char *dump = getenv("LIBK_DUMP"); if(dump){ char t[512]; strncpy(t, dump, sizeof t - 1); t[sizeof t - 1] = 0; for(char *p = strtok(t, ","); p; p = strtok(NULL, ",")) dump_file(p); }
  sc(231, rc, 0, 0, 0, 0, 0); for(;;);
}
__asm__(".text\n.globl _start\n_start:\n  xor %ebp, %ebp\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call hosted_start\n");
void hal_irq_on(void){}
/* the test host has no screen of its own: the interpreter's bare-metal window backend finds none (the headless "test" backend is used instead) */
int hal_screen(int *w, int *h){ (void)w; (void)h; return 0; }
void hal_screen_release(void){}
void hal_present(const uint32_t *px, int w, int h){ (void)px; (void)w; (void)h; }
int hal_key_pop(char *k, int *d){ (void)k; (void)d; return 0; }
int hal_mouse_pop(int *a, int *b, int *c, int *d){ (void)a; (void)b; (void)c; (void)d; return 0; }
void hal_beep(double f, double ms){ (void)f; (void)ms; }
void hal_cursor(int x, int y){ (void)x; (void)y; }
