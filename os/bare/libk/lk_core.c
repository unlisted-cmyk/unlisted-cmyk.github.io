/* libk core: heap, strings, ctype, errno, environment, qsort, setjmp, exit, and stubs for what a bare machine does not have. */
#include "lk.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <setjmp.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/utsname.h>
#include <sys/sysinfo.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#undef toupper
#undef tolower
#undef isalpha
#undef isdigit
#undef isalnum
#undef isspace
#undef isupper
#undef islower
#undef isprint
#undef ispunct
#undef isxdigit
static int lk_errno;
int *__errno_location(void){ return &lk_errno; }

/* ======================================================================= heap */
/* One block = 16-byte header + payload.  Small blocks (<= 1024) live in size-class free lists and are never merged; large blocks are kept in a
   contiguous chain (size + size of the previous block) so neighbours can be merged when freed.
   There are two heaps: H0 for the running program (thrown away between runs) and H1 for the file system (persistent). */
typedef struct B { size_t sz; size_t psz; } B;             /* sz = payload | 1 free | 2 small */
typedef struct FB { struct FB *next, *prev; } FB;           /* lives in the payload of a free large block */
#define HDR 16
#define SMALL_MAX 1024
typedef struct { char *base, *end; FB *freel; FB *sm_free[SMALL_MAX / 16 + 1]; char *sm_cur, *sm_end; size_t used; } Heap;
static Heap H0, H1;

static inline size_t b_size(B *b){ return b->sz & ~(size_t)15; }
static inline B *b_next(Heap *h, B *b){ char *n = (char *)b + HDR + b_size(b); return n >= h->end ? NULL : (B *)n; }
static void fl_remove(Heap *h, FB *f){ if(f->prev) f->prev->next = f->next; else h->freel = f->next; if(f->next) f->next->prev = f->prev; }
static void fl_push(Heap *h, FB *f){ f->prev = NULL; f->next = h->freel; if(h->freel) h->freel->prev = f; h->freel = f; }

static void heap_init(Heap *h, void *base, size_t size){
  char *b = (char *)(((uintptr_t)base + 15) & ~(uintptr_t)15); size -= (size_t)(b - (char *)base); size &= ~(size_t)15;
  memset(h, 0, sizeof *h); h->base = b; h->end = b + size;
  B *f = (B *)b; f->sz = (size - HDR) | 1; f->psz = 0; fl_push(h, (FB *)((char *)f + HDR));
}
static void *large_alloc(Heap *h, size_t n){
  n = (n + 15) & ~(size_t)15; if(n < 32) n = 32;
  for(FB *f = h->freel; f; f = f->next){
    B *b = (B *)((char *)f - HDR); size_t s = b_size(b); if(s < n) continue;
    fl_remove(h, f);
    if(s >= n + HDR + 32){
      B *r = (B *)((char *)b + HDR + n); r->sz = (s - n - HDR) | 1; r->psz = n; b->sz = n; B *nx = b_next(h, r); if(nx) nx->psz = b_size(r);
      fl_push(h, (FB *)((char *)r + HDR));
    } else b->sz = s;
    h->used += b_size(b);
    return (char *)b + HDR;
  }
  return NULL;
}
static void large_free(Heap *h, B *b){
  h->used -= b_size(b); size_t s = b_size(b); B *nx = b_next(h, b);
  if(nx && (nx->sz & 1)){ fl_remove(h, (FB *)((char *)nx + HDR)); s += HDR + b_size(nx); nx = (B *)((char *)b + HDR + s); if((char *)nx >= h->end) nx = NULL; }
  if(b->psz){ B *pv = (B *)((char *)b - HDR - b->psz); if(pv->sz & 1){ fl_remove(h, (FB *)((char *)pv + HDR)); s += HDR + b_size(pv); b = pv; } }
  b->sz = s | 1; if(nx) nx->psz = s; fl_push(h, (FB *)((char *)b + HDR));
}
static void *hm(Heap *h, size_t n){
  if(n > ((size_t)1 << 40)){ errno = ENOMEM; return NULL; }
  if(n <= SMALL_MAX){
    size_t c = (n + 15) >> 4; if(!c) c = 1;
    FB *f = h->sm_free[c]; if(f){ h->sm_free[c] = f->next; return f; }
    size_t need = HDR + c * 16;
    if((size_t)(h->sm_end - h->sm_cur) < need){ char *slab = large_alloc(h, 64 * 1024); if(!slab){ errno = ENOMEM; return NULL; } h->sm_cur = slab; h->sm_end = slab + 64 * 1024; }
    B *b = (B *)h->sm_cur; h->sm_cur += need; b->sz = c * 16 | 2; b->psz = 0; return (char *)b + HDR;
  }
  void *p = large_alloc(h, n); if(!p) errno = ENOMEM; return p;
}
static void hf(Heap *h, void *p){
  B *b = (B *)((char *)p - HDR);
  if(b->sz & 2){ size_t c = b_size(b) >> 4; FB *f = (FB *)p; f->next = h->sm_free[c]; h->sm_free[c] = f; return; }
  large_free(h, b);
}
static inline Heap *heap_of(void *p){ return ((char *)p >= H1.base && (char *)p < H1.end) ? &H1 : &H0; }
void *malloc(size_t n){ return hm(&H0, n); }
void free(void *p){ if(p) hf(heap_of(p), p); }
void *calloc(size_t a, size_t b){ if(b && a > ((size_t)1 << 40) / b){ errno = ENOMEM; return NULL; } size_t n = a * b; void *p = malloc(n); if(p) memset(p, 0, n); return p; }
void *realloc(void *p, size_t n){
  if(!p) return malloc(n); if(!n){ free(p); return NULL; }
  B *b = (B *)((char *)p - HDR); size_t cap = b_size(b); if(n <= cap) return p;
  void *q = malloc(n); if(!q) return NULL; memcpy(q, p, cap); free(p); return q;
}
/* persistent heap (file system) */
void *lk_pmalloc(size_t n){ return hm(&H1, n); }
void lk_pfree(void *p){ if(p) hf(&H1, p); }
void *lk_prealloc(void *p, size_t n){ if(!p) return hm(&H1, n); B *b = (B *)((char *)p - HDR); size_t cap = b_size(b); if(n <= cap) return p; void *q = hm(&H1, n); if(!q) return NULL; memcpy(q, p, cap); hf(&H1, p); return q; }
size_t libk_heap_used(void){ return H0.used; } size_t lk_pheap_used(void){ return H1.used; }
/* the kernel gives one big block: the first 1/4 (max 96 MB) is the persistent file system, the rest is the program heap */
static void *main_base; static size_t main_size;
void libk_heap_boot(void){
  void *b; size_t sz; hal_heap(&b, &sz); size_t fsz = sz / 4; if(fsz > ((size_t)96 << 20)) fsz = (size_t)96 << 20; fsz &= ~(size_t)4095;
  heap_init(&H1, b, fsz); main_base = (char *)b + fsz; main_size = sz - fsz; heap_init(&H0, main_base, main_size);
}
void libk_heap_reset(void){ heap_init(&H0, main_base, main_size); }

/* ======================================================================= memory / strings */
#ifdef LIBK_MEMFUNCS      /* the kernel already has these in rt_kernel.c */
void *memset(void *d, int c, size_t n){ unsigned char *p = d; while(n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n){ unsigned char *p = d; const unsigned char *q = s; while(n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, size_t n){ unsigned char *p = d; const unsigned char *q = s; if(p < q) while(n--) *p++ = *q++; else { p += n; q += n; while(n--) *--p = *--q; } return d; }
int memcmp(const void *a, const void *b, size_t n){ const unsigned char *x = a, *y = b; while(n--){ if(*x != *y) return *x - *y; x++; y++; } return 0; }
#endif
void *memchr(const void *s, int c, size_t n){ const unsigned char *p = s; while(n--){ if(*p == (unsigned char)c) return (void *)p; p++; } return NULL; }
size_t strlen(const char *s){ const char *p = s; while(*p) p++; return (size_t)(p - s); }
int strcmp(const char *a, const char *b){ while(*a && *a == *b){ a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
int strncmp(const char *a, const char *b, size_t n){ while(n && *a && *a == *b){ a++; b++; n--; } return n ? (unsigned char)*a - (unsigned char)*b : 0; }
char *strcpy(char *d, const char *s){ char *r = d; while((*d++ = *s++)) ; return r; }
char *strncpy(char *d, const char *s, size_t n){ size_t i = 0; for(; i < n && s[i]; i++) d[i] = s[i]; for(; i < n; i++) d[i] = 0; return d; }
char *strcat(char *d, const char *s){ strcpy(d + strlen(d), s); return d; }
char *strncat(char *d, const char *s, size_t n){ char *p = d + strlen(d); size_t i = 0; for(; i < n && s[i]; i++) p[i] = s[i]; p[i] = 0; return d; }
char *strchr(const char *s, int c){ for(;; s++){ if(*s == (char)c) return (char *)s; if(!*s) return NULL; } }
char *strrchr(const char *s, int c){ const char *r = NULL; for(;; s++){ if(*s == (char)c) r = s; if(!*s) return (char *)r; } }
char *strstr(const char *h, const char *n){ size_t l = strlen(n); if(!l) return (char *)h; for(; *h; h++) if(*h == *n && !strncmp(h, n, l)) return (char *)h; return NULL; }
size_t strspn(const char *s, const char *a){ size_t n = 0; while(s[n] && strchr(a, s[n])) n++; return n; }
size_t strcspn(const char *s, const char *r){ size_t n = 0; while(s[n] && !strchr(r, s[n])) n++; return n; }
char *strpbrk(const char *s, const char *a){ for(; *s; s++) if(strchr(a, *s)) return (char *)s; return NULL; }
char *strtok_r(char *s, const char *d, char **sv){
  if(!s) s = *sv; if(!s) return NULL; s += strspn(s, d); if(!*s){ *sv = NULL; return NULL; }
  char *e = s + strcspn(s, d); if(*e){ *e = 0; *sv = e + 1; } else *sv = NULL; return s;
}
char *strtok(char *s, const char *d){ static char *sv; return strtok_r(s, d, &sv); }
char *strdup(const char *s){ size_t n = strlen(s) + 1; char *p = malloc(n); if(p) memcpy(p, s, n); return p; }
static int lw(int c){ return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int strcasecmp(const char *a, const char *b){ while(*a && lw((unsigned char)*a) == lw((unsigned char)*b)){ a++; b++; } return lw((unsigned char)*a) - lw((unsigned char)*b); }
int strncasecmp(const char *a, const char *b, size_t n){ while(n && *a && lw((unsigned char)*a) == lw((unsigned char)*b)){ a++; b++; n--; } return n ? lw((unsigned char)*a) - lw((unsigned char)*b) : 0; }
int __popcountdi2(long long x){ unsigned long long v = (unsigned long long)x; int n = 0; while(v){ n += (int)(v & 1); v >>= 1; } return n; }
long long llabs(long long x){ return x < 0 ? -x : x; } long labs(long x){ return x < 0 ? -x : x; } int abs(int x){ return x < 0 ? -x : x; }

char *strerror(int e){
  switch(e){ case 0: return (char *)"Success"; case EPERM: return (char *)"Operation not permitted"; case ENOENT: return (char *)"No such file or directory"; case EIO: return (char *)"Input/output error";
    case EBADF: return (char *)"Bad file descriptor"; case EAGAIN: return (char *)"Resource temporarily unavailable"; case ENOMEM: return (char *)"Cannot allocate memory"; case EACCES: return (char *)"Permission denied";
    case EEXIST: return (char *)"File exists"; case ENOTDIR: return (char *)"Not a directory"; case EISDIR: return (char *)"Is a directory"; case EINVAL: return (char *)"Invalid argument"; case EMFILE: return (char *)"Too many open files";
    case ENOSPC: return (char *)"No space left on device"; case ESPIPE: return (char *)"Illegal seek"; case ENOSYS: return (char *)"Function not implemented"; case ENOTEMPTY: return (char *)"Directory not empty";
    case ERANGE: return (char *)"Numerical result out of range"; case EDOM: return (char *)"Numerical argument out of domain"; case ETIMEDOUT: return (char *)"Connection timed out"; case EAFNOSUPPORT: return (char *)"Address family not supported by protocol";
    case ENETUNREACH: return (char *)"Network is unreachable"; case ECONNREFUSED: return (char *)"Connection refused"; case ENOTSUP: return (char *)"Operation not supported"; }
  return (char *)"Unknown error";
}

/* ======================================================================= ctype (glibc's table layout) */
static unsigned short ct_tab[384]; static int ct_lo[384], ct_up[384]; static const unsigned short *ct_p; static const int32_t *ct_lp, *ct_up_p; static int ct_ready;
static void ct_init(void){
  for(int c = -128; c < 256; c++){
    unsigned short m = 0; int u = c, l = c;
    if(c >= 0 && c < 128){
      if(c >= 'A' && c <= 'Z'){ m |= 0x100 | 0x400 | 0x8; l = c + 32; } if(c >= 'a' && c <= 'z'){ m |= 0x200 | 0x400 | 0x8; u = c - 32; }
      if(c >= '0' && c <= '9') m |= 0x800 | 0x8; if((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) m |= 0x1000;
      if(c == ' ' || (c >= 9 && c <= 13)) m |= 0x2000; if(c >= 32 && c < 127) m |= 0x4000; if(c > 32 && c < 127) m |= 0x8000; if(c == ' ' || c == '\t') m |= 0x1; if(c < 32 || c == 127) m |= 0x2;
      if(c > 32 && c < 127 && !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) m |= 0x4;
    }
    ct_tab[c + 128] = m; ct_lo[c + 128] = l; ct_up[c + 128] = u;
  }
  ct_p = ct_tab + 128; ct_lp = (const int32_t *)ct_lo + 128; ct_up_p = (const int32_t *)ct_up + 128; ct_ready = 1;
}
const unsigned short **__ctype_b_loc(void){ if(!ct_ready) ct_init(); return &ct_p; }
const int32_t **__ctype_tolower_loc(void){ if(!ct_ready) ct_init(); return &ct_lp; }
const int32_t **__ctype_toupper_loc(void){ if(!ct_ready) ct_init(); return &ct_up_p; }
int toupper(int c){ return c >= 'a' && c <= 'z' ? c - 32 : c; } int tolower(int c){ return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int isalpha(int c){ return (c | 32) >= 'a' && (c | 32) <= 'z'; } int isdigit(int c){ return c >= '0' && c <= '9'; } int isalnum(int c){ return isalpha(c) || isdigit(c); }
int isspace(int c){ return c == ' ' || (c >= 9 && c <= 13); } int isupper(int c){ return c >= 'A' && c <= 'Z'; } int islower(int c){ return c >= 'a' && c <= 'z'; }
int isprint(int c){ return c >= 32 && c < 127; } int ispunct(int c){ return c > 32 && c < 127 && !isalnum(c); } int isxdigit(int c){ return isdigit(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }

/* ======================================================================= environment */
char **environ; static int env_n, env_cap;
static void env_boot(void){ if(environ) return; env_cap = 32; environ = calloc((size_t)env_cap, sizeof(char *)); env_n = 0; }
static int env_find(const char *k, size_t kl){ for(int i = 0; i < env_n; i++) if(!strncmp(environ[i], k, kl) && environ[i][kl] == '=') return i; return -1; }
char *getenv(const char *k){ env_boot(); size_t kl = strlen(k); int i = env_find(k, kl); return i < 0 ? NULL : environ[i] + kl + 1; }
int setenv(const char *k, const char *v, int ow){
  env_boot(); size_t kl = strlen(k), vl = strlen(v); int i = env_find(k, kl); if(i >= 0 && !ow) return 0;
  char *s = malloc(kl + vl + 2); if(!s) return -1; memcpy(s, k, kl); s[kl] = '='; memcpy(s + kl + 1, v, vl + 1);
  if(i >= 0){ environ[i] = s; return 0; }
  if(env_n + 2 >= env_cap){ env_cap *= 2; environ = realloc(environ, (size_t)env_cap * sizeof(char *)); }
  environ[env_n++] = s; environ[env_n] = NULL; return 0;
}
void libk_setenv(const char *k, const char *v){ setenv(k, v, 1); }

/* ======================================================================= qsort (heap sort: no recursion, no extra memory) */
static void sw(char *a, char *b, size_t n){ while(n--){ char t = *a; *a++ = *b; *b++ = t; } }
static void sift(char *base, size_t n, size_t sz, size_t i, int (*cmp)(const void *, const void *)){
  for(;;){ size_t l = 2 * i + 1, r = l + 1, m = i;
    if(l < n && cmp(base + l * sz, base + m * sz) > 0) m = l; if(r < n && cmp(base + r * sz, base + m * sz) > 0) m = r;
    if(m == i) return; sw(base + i * sz, base + m * sz, sz); i = m; }
}
void qsort(void *b, size_t n, size_t sz, int (*cmp)(const void *, const void *)){
  if(n < 2 || !sz) return; char *base = b;
  if(n < 12){ for(size_t i = 1; i < n; i++) for(size_t j = i; j > 0 && cmp(base + (j - 1) * sz, base + j * sz) > 0; j--) sw(base + (j - 1) * sz, base + j * sz, sz); return; }
  /* heap sort is not stable; the interpreter only needs an ordering.  A merge sort keeps equal keys in order, which makes output deterministic like glibc's. */
  char *tmp = malloc(n * sz); if(!tmp){ for(size_t i = n / 2; i-- > 0;) sift(base, n, sz, i, cmp); for(size_t e = n - 1; e > 0; e--){ sw(base, base + e * sz, sz); sift(base, e, sz, 0, cmp); } return; }
  for(size_t w = 1; w < n; w *= 2){
    for(size_t lo = 0; lo < n; lo += 2 * w){
      size_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n, i = lo, j = mid, k = lo;
      while(i < mid && j < hi){ if(cmp(base + j * sz, base + i * sz) < 0){ memcpy(tmp + k * sz, base + j * sz, sz); j++; } else { memcpy(tmp + k * sz, base + i * sz, sz); i++; } k++; }
      while(i < mid){ memcpy(tmp + k * sz, base + i * sz, sz); i++; k++; } while(j < hi){ memcpy(tmp + k * sz, base + j * sz, sz); j++; k++; }
    }
    memcpy(base, tmp, n * sz);
  }
  free(tmp);
}

/* ======================================================================= setjmp / longjmp (x86-64) */
__asm__(
".text\n.globl _setjmp\n.globl setjmp\n.globl __sigsetjmp\n.globl longjmp\n.globl siglongjmp\n"
"_setjmp:\nsetjmp:\n__sigsetjmp:\n"
"  mov %rbx, 0(%rdi)\n  mov %rbp, 8(%rdi)\n  mov %r12, 16(%rdi)\n  mov %r13, 24(%rdi)\n  mov %r14, 32(%rdi)\n  mov %r15, 40(%rdi)\n"
"  lea 8(%rsp), %rdx\n  mov %rdx, 48(%rdi)\n  mov (%rsp), %rdx\n  mov %rdx, 56(%rdi)\n  xor %eax, %eax\n  ret\n"
"longjmp:\nsiglongjmp:\n"
"  mov %esi, %eax\n  test %eax, %eax\n  jnz 1f\n  inc %eax\n1:\n"
"  mov 0(%rdi), %rbx\n  mov 8(%rdi), %rbp\n  mov 16(%rdi), %r12\n  mov 24(%rdi), %r13\n  mov 32(%rdi), %r14\n  mov 40(%rdi), %r15\n"
"  mov 48(%rdi), %rsp\n  jmp *56(%rdi)\n");

/* ======================================================================= exit / atexit */
static void (*at_fn[32])(void); static int at_n; static void (*exit_hook)(int); static volatile int abort_req;
int atexit(void (*f)(void)){ if(at_n >= 32) return -1; at_fn[at_n++] = f; return 0; }
void libk_set_exit_hook(void (*fn)(int)){ exit_hook = fn; }
void libk_abort_request(void){ abort_req = 1; } int libk_abort_pending(void){ return abort_req; }
void libk_clear_abort(void){ abort_req = 0; }
void lk_do_exit(int rc);
static void final_exit(int rc){ lk_do_exit(rc); hal_poweroff(); for(;;) hal_idle(); }
void exit(int rc){ while(at_n > 0) at_fn[--at_n](); fflush(NULL); final_exit(rc); __builtin_unreachable(); }
void _exit(int rc){ final_exit(rc); __builtin_unreachable(); }
void abort(void){ fputs("abort()\n", stderr); final_exit(134); __builtin_unreachable(); }

/* ======================================================================= signals, processes, users: nothing to do on a one-process machine */
typedef void (*sighandler_t)(int);
sighandler_t signal(int s, sighandler_t h){ (void)s; (void)h; return SIG_DFL; }
int sigaction(int s, const struct sigaction *a, struct sigaction *o){ (void)s; (void)a; if(o) memset(o, 0, sizeof *o); return 0; }
int sigemptyset(sigset_t *s){ memset(s, 0, sizeof *s); return 0; }
int raise(int s){ (void)s; return 0; } int kill(pid_t p, int s){ (void)p; (void)s; errno = EPERM; return -1; }
pid_t fork(void){ errno = ENOSYS; return -1; } int execvp(const char *f, char *const a[]){ (void)f; (void)a; errno = ENOSYS; return -1; }
pid_t waitpid(pid_t p, int *st, int o){ (void)p; (void)st; (void)o; errno = ECHILD; return -1; }
int system(const char *c){ (void)c; errno = ENOSYS; return -1; } FILE *popen(const char *c, const char *m){ (void)c; (void)m; errno = ENOSYS; return NULL; } int pclose(FILE *f){ (void)f; return -1; }
pid_t getpid(void){ return 100; } uid_t getuid(void){ return 0; } uid_t geteuid(void){ return 0; } gid_t getgid(void){ return 0; } gid_t getegid(void){ return 0; }
int setpgid(pid_t a, pid_t b){ (void)a; (void)b; return 0; } int setpriority(int w, id_t i, int p){ (void)w; (void)i; (void)p; return 0; }
int pipe(int f[2]){ (void)f; errno = ENOSYS; return -1; } int dup2(int a, int b){ (void)a; return b; }
long syscall(long n, ...){ (void)n; errno = ENOSYS; return -1; }
long sysconf(int n){ (void)n; return n == _SC_PAGESIZE ? 4096 : n == _SC_NPROCESSORS_ONLN ? 1 : -1; }
int uname(struct utsname *u){ memset(u, 0, sizeof *u); strcpy(u->sysname, "LogOS"); strcpy(u->nodename, "logos"); strcpy(u->release, "bare"); strcpy(u->version, "1"); strcpy(u->machine, "x86_64"); return 0; }
int gethostname(char *n, size_t l){ strncpy(n, "logos", l); return 0; } int sethostname(const char *n, size_t l){ (void)n; (void)l; return 0; }
int sysinfo(struct sysinfo *s){ memset(s, 0, sizeof *s); s->uptime = (long)(hal_now_us() / 1000000); s->mem_unit = 1; void *b; size_t sz; hal_heap(&b, &sz); s->totalram = sz; s->freeram = sz - libk_heap_used(); s->procs = 1; return 0; }
int reboot(int c){ if(c == (int)RB_AUTOBOOT) hal_reboot(); hal_poweroff(); return 0; } void sync(void){}
int mount(const char *a, const char *b, const char *c, unsigned long d, const void *e){ (void)a; (void)b; (void)c; (void)d; (void)e; errno = ENOSYS; return -1; }
int umount(const char *a){ (void)a; errno = ENOSYS; return -1; } int umount2(const char *a, int f){ (void)a; (void)f; errno = ENOSYS; return -1; }
int ioctl(int fd, unsigned long r, ...){ (void)fd; (void)r; errno = ENOTTY; return -1; }
int tcgetattr(int fd, struct termios *t){ (void)fd; memset(t, 0, sizeof *t); return 0; } int tcsetattr(int fd, int a, const struct termios *t){ (void)fd; (void)a; (void)t; return 0; }
void cfmakeraw(struct termios *t){ (void)t; } int cfsetispeed(struct termios *t, speed_t s){ (void)t; (void)s; return 0; } int cfsetospeed(struct termios *t, speed_t s){ (void)t; (void)s; return 0; }
void *dlopen(const char *f, int fl){ (void)f; (void)fl; return NULL; } void *dlsym(void *h, const char *s){ (void)h; (void)s; return NULL; } int dlclose(void *h){ (void)h; return 0; }
char *dlerror(void){ return (char *)"dynamic libraries are not available in LogOS (bare)"; }

/* ======================================================================= sockets: there is no network stack yet */
#define NONET(T) { errno = ENETUNREACH; return (T)-1; }
int socket(int a, int b, int c) NONET(int)
int bind(int f, const struct sockaddr *a, socklen_t l) NONET(int)
int listen(int f, int b) NONET(int)
int accept(int f, struct sockaddr *a, socklen_t *l) NONET(int)
int connect(int f, const struct sockaddr *a, socklen_t l) NONET(int)
ssize_t recv(int f, void *b, size_t n, int fl) NONET(ssize_t)
ssize_t send(int f, const void *b, size_t n, int fl) NONET(ssize_t)
ssize_t recvfrom(int f, void *b, size_t n, int fl, struct sockaddr *a, socklen_t *l) NONET(ssize_t)
ssize_t sendto(int f, const void *b, size_t n, int fl, const struct sockaddr *a, socklen_t l) NONET(ssize_t)
int setsockopt(int f, int l, int o, const void *v, socklen_t n) NONET(int)
int getsockopt(int f, int l, int o, void *v, socklen_t *n) NONET(int)
int getsockname(int f, struct sockaddr *a, socklen_t *l) NONET(int)
int getaddrinfo(const char *n, const char *s, const struct addrinfo *h, struct addrinfo **r){ (void)n; (void)s; (void)h; *r = NULL; return EAI_FAIL; }
void freeaddrinfo(struct addrinfo *a){ (void)a; }
int inet_pton(int af, const char *s, void *d){
  if(af != AF_INET) return -1; unsigned char *o = d; int part = 0; unsigned v = 0, nd = 0;
  for(;; s++){ if(*s >= '0' && *s <= '9'){ v = v * 10 + (unsigned)(*s - '0'); nd++; if(v > 255 || nd > 3) return 0; } else if(*s == '.' || !*s){ if(!nd) return 0; o[part++] = (unsigned char)v; v = nd = 0; if(!*s) break; if(part == 4) return 0; } else return 0; }
  return part == 4;
}
const char *inet_ntop(int af, const void *s, char *d, socklen_t n){
  if(af != AF_INET){ errno = EAFNOSUPPORT; return NULL; } const unsigned char *o = s; char t[20]; int k = 0;
  for(int i = 0; i < 4; i++){ int v = o[i]; if(v >= 100) t[k++] = (char)('0' + v / 100); if(v >= 10) t[k++] = (char)('0' + v / 10 % 10); t[k++] = (char)('0' + v % 10); if(i < 3) t[k++] = '.'; }
  t[k] = 0; if((socklen_t)k + 1 > n){ errno = ENOSPC; return NULL; } strcpy(d, t); return d;
}

/* ======================================================================= mmap: anonymous memory only */
void *mmap(void *a, size_t n, int pr, int fl, int fd, off_t off){
  (void)a; (void)pr; (void)fd; (void)off; if(!(fl & MAP_ANONYMOUS)){ errno = ENODEV; return MAP_FAILED; }
  char *p = malloc(n + 4096 + 16); if(!p){ errno = ENOMEM; return MAP_FAILED; }
  char *al = (char *)(((uintptr_t)p + 16 + 4095) & ~(uintptr_t)4095); ((void **)al)[-1] = p; memset(al, 0, n); return al;
}
int munmap(void *a, size_t n){ (void)n; if(a) free(((void **)a)[-1]); return 0; } int mprotect(void *a, size_t n, int p){ (void)a; (void)n; (void)p; return 0; }
size_t strnlen(const char *s, size_t n){ size_t i = 0; while(i < n && s[i]) i++; return i; }
#undef htons
#undef htonl
#undef ntohs
#undef ntohl
uint16_t htons(uint16_t v){ return (uint16_t)((v >> 8) | (v << 8)); } uint16_t ntohs(uint16_t v){ return htons(v); }
uint32_t htonl(uint32_t v){ return __builtin_bswap32(v); } uint32_t ntohl(uint32_t v){ return __builtin_bswap32(v); }
unsigned long long gnu_dev_makedev(unsigned maj, unsigned min){ return ((unsigned long long)(maj & 0xfffff000u) << 32) | ((maj & 0xfffu) << 8) | ((unsigned long long)(min & 0xffffff00u) << 12) | (min & 0xffu); }
unsigned gnu_dev_major(unsigned long long d){ return (unsigned)(((d >> 32) & 0xfffff000u) | ((d >> 8) & 0xfffu)); } unsigned gnu_dev_minor(unsigned long long d){ return (unsigned)(((d >> 12) & 0xffffff00u) | (d & 0xffu)); }
