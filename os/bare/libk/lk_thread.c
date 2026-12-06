/* libk threads (cooperative), time, sleeping, poll/select.  A thread only gives up the CPU when it blocks (mutex, condition, sleep, poll, read)
   or calls sched_yield, which is exactly how the interpreter's global lock already behaves. */
#include "lk.h"
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <sys/time.h>
#include <poll.h>
#include <sys/select.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

int lk_con_pump(void);
void lk_fs_reset(void); void lk_stdio_reset(void); void libk_heap_boot(void); void libk_heap_reset(void); void fs_boot(void); void libk_clear_abort(void);

#define MAXT 40
enum { T_FREE, T_RUN, T_DEAD };
typedef struct { uint64_t rsp; char *stack; int state, blocked, detached; void *(*fn)(void *); void *arg; void *ret; void *tls; } T;
static T th[MAXT]; static int cur;            /* th[0] = the supervisor (the kernel's own stack) */
static volatile int run_active, run_done; static int run_rc;
static long long wall0_us; static uint64_t mono0;

__asm__(
".text\n.globl lk_switch\nlk_switch:\n"
"  push %rbp\n  push %rbx\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
"  mov %rsp, (%rdi)\n  mov %rsi, %rsp\n"
"  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbx\n  pop %rbp\n  ret\n");
void lk_switch(uint64_t *save, uint64_t to);

extern void *logl_tls_get(void) __attribute__((weak)); extern void logl_tls_set(void *) __attribute__((weak));
static void switch_to(int n){ int from = cur; if(logl_tls_get) th[from].tls = logl_tls_get(); cur = n; lk_switch(&th[from].rsp, th[n].rsp); if(logl_tls_set) logl_tls_set(th[cur].tls); }

/* ---- the scheduler ---- */
static int pick_next(void){ for(int i = 1; i <= MAXT; i++){ int n = (cur + i) % MAXT; if(n && th[n].state == T_RUN) return n; } return -1; }
void lk_do_exit(int rc);
void libk_yield(void){
  if(!run_active) return;
  if(libk_abort_pending() && cur != 0) lk_do_exit(130);
  int n = pick_next(); if(n < 0 || n == cur) return; switch_to(n);
}
void lk_block(void){        /* wait for something: let the others run; if everybody is waiting, sleep until the next interrupt */
  th[cur].blocked = 1;
  int all = 1; for(int i = 1; i < MAXT; i++) if(th[i].state == T_RUN && !th[i].blocked){ all = 0; break; }
  if(all) hal_idle();
  libk_yield(); th[cur].blocked = 0;
}
static void thread_entry(void){
  if(logl_tls_set) logl_tls_set(NULL);
  T *t = &th[cur]; t->ret = t->fn(t->arg); t->state = T_DEAD;
  for(;;){ int n = pick_next(); if(n < 0) n = 0; switch_to(n); }
}
void lk_do_exit(int rc){
  if(!run_active){ hal_poweroff(); for(;;) hal_idle(); }
  run_rc = rc; run_done = 1; if(cur != 0) switch_to(0);
  for(;;) hal_idle();     /* exit() from the supervisor itself: nothing sensible to do */
}
void *libk_stack_alloc(size_t n){ return malloc(n); }
static int spawn(void *(*fn)(void *), void *arg, size_t stack, int detached){
  int n = 1; while(n < MAXT && th[n].state != T_FREE) n++; if(n >= MAXT) return -1;
  if(stack < 65536) stack = 65536; char *s = malloc(stack + 64); if(!s) return -1;
  uint64_t top = ((uint64_t)(uintptr_t)(s + stack)) & ~(uint64_t)15; uint64_t *sp = (uint64_t *)top;
  *--sp = 0;                       /* fake return address of thread_entry (keeps the ABI alignment) */
  *--sp = (uint64_t)(uintptr_t)thread_entry;
  for(int i = 0; i < 6; i++) *--sp = 0;
  th[n].rsp = (uint64_t)(uintptr_t)sp; th[n].stack = s; th[n].state = T_RUN; th[n].blocked = 0; th[n].detached = detached; th[n].fn = fn; th[n].arg = arg; th[n].ret = NULL;
  return n;
}

/* ---- run one program: main thread on a big stack; returns its exit code ---- */
static struct { int (*fn)(void *); void *arg; } mw;
static void *main_wrap(void *unused){ (void)unused; int rc = mw.fn(mw.arg); lk_do_exit(rc); return NULL; }
int libk_run(int (*fn)(void *), void *arg, size_t stack){
  libk_heap_reset(); lk_fs_reset(); lk_stdio_reset(); libk_clear_abort();
  memset(th, 0, sizeof th); cur = 0; th[0].state = T_RUN; run_done = 0; run_rc = 0; run_active = 1;
  mw.fn = fn; mw.arg = arg; int n = spawn(main_wrap, NULL, stack, 0); if(n < 0){ run_active = 0; return 127; }
  switch_to(n);
  while(!run_done){ int k = pick_next(); if(k < 0) hal_idle(); else switch_to(k); }   /* only reached if a thread hands control back without exiting */
  run_active = 0; hal_irq_on(); return run_rc;
}

/* ---- pthreads ---- */
int pthread_attr_init(pthread_attr_t *a){ memset(a, 0, sizeof *a); return 0; }
int pthread_attr_setdetachstate(pthread_attr_t *a, int s){ (void)a; (void)s; return 0; }
int pthread_attr_setstacksize(pthread_attr_t *a, size_t n){ *(size_t *)a = n; return 0; }
int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg){
  size_t ss = a ? *(const size_t *)a : 0; if(ss == 0 || ss > ((size_t)1 << 20)) ss = (size_t)1 << 20;     /* 8 MB requests are clamped: the machine has no virtual memory */
  int n = spawn(fn, arg, ss, 0); if(n < 0) return EAGAIN; if(t) *t = (pthread_t)n; return 0;
}
int pthread_join(pthread_t t, void **ret){ int n = (int)t; if(n <= 0 || n >= MAXT) return ESRCH; while(th[n].state == T_RUN) lk_block(); if(ret) *ret = th[n].ret; return 0; }
pthread_t pthread_self(void){ return (pthread_t)cur; }
int pthread_detach(pthread_t t){ (void)t; return 0; }
int sched_yield(void){ libk_yield(); return 0; }
typedef struct { int owner, count; } KM;      /* fits in pthread_mutex_t; all-zero = unlocked (PTHREAD_MUTEX_INITIALIZER) */
int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a){ (void)a; memset(m, 0, sizeof *m); return 0; }
int pthread_mutex_destroy(pthread_mutex_t *m){ (void)m; return 0; }
int pthread_mutex_lock(pthread_mutex_t *mm){ KM *m = (KM *)mm; int me = cur + 1; if(m->owner == me){ m->count++; return 0; } while(m->owner) lk_block(); m->owner = me; m->count = 1; return 0; }
int pthread_mutex_trylock(pthread_mutex_t *mm){ KM *m = (KM *)mm; int me = cur + 1; if(m->owner == me){ m->count++; return 0; } if(m->owner) return EBUSY; m->owner = me; m->count = 1; return 0; }
int pthread_mutex_unlock(pthread_mutex_t *mm){ KM *m = (KM *)mm; if(m->owner && --m->count <= 0){ m->owner = 0; m->count = 0; } return 0; }
typedef struct { int waiters, signals; } KC;
int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a){ (void)a; memset(c, 0, sizeof *c); return 0; }
int pthread_cond_destroy(pthread_cond_t *c){ (void)c; return 0; }
int pthread_cond_signal(pthread_cond_t *cc){ KC *c = (KC *)cc; if(c->signals < c->waiters) c->signals++; return 0; }
int pthread_cond_broadcast(pthread_cond_t *cc){ KC *c = (KC *)cc; c->signals = c->waiters; return 0; }
static long long realtime_us(void){ return wall0_us + (long long)(hal_now_us() - mono0); }
static int cond_wait(pthread_cond_t *cc, pthread_mutex_t *m, long long deadline_us){
  KC *c = (KC *)cc; int rc = 0; pthread_mutex_unlock(m); c->waiters++;
  for(;;){ if(c->signals > 0){ c->signals--; break; } if(deadline_us >= 0 && realtime_us() >= deadline_us){ rc = ETIMEDOUT; break; } lk_block(); }
  c->waiters--; if(c->signals > c->waiters) c->signals = c->waiters; pthread_mutex_lock(m); return rc;
}
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m){ return cond_wait(c, m, -1); }
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts){ return cond_wait(c, m, (long long)ts->tv_sec * 1000000LL + ts->tv_nsec / 1000); }

/* ---- time ---- */
static void time_boot(void){ wall0_us = hal_wall_s() * 1000000LL; mono0 = hal_now_us(); }
time_t time(time_t *t){ time_t v = (time_t)(realtime_us() / 1000000); if(t) *t = v; return v; }
int gettimeofday(struct timeval *tv, void *tz){ (void)tz; long long u = realtime_us(); tv->tv_sec = u / 1000000; tv->tv_usec = u % 1000000; return 0; }
int settimeofday(const struct timeval *tv, const struct timezone *tz){ (void)tv; (void)tz; return 0; }
int clock_gettime(clockid_t id, struct timespec *ts){
  long long u = (id == CLOCK_REALTIME) ? realtime_us() : (long long)(hal_now_us() - mono0) + 1000000LL; ts->tv_sec = u / 1000000; ts->tv_nsec = (long)(u % 1000000) * 1000; return 0;
}
static void sleep_us(long long us){ uint64_t end = hal_now_us() + (uint64_t)(us > 0 ? us : 0); do { if(libk_abort_pending()) break; lk_block(); } while(hal_now_us() < end); }
int usleep(useconds_t us){ sleep_us(us); return 0; }
int nanosleep(const struct timespec *r, struct timespec *rem){ sleep_us((long long)r->tv_sec * 1000000LL + r->tv_nsec / 1000); if(rem) rem->tv_sec = rem->tv_nsec = 0; return 0; }
unsigned sleep(unsigned s){ sleep_us((long long)s * 1000000LL); return 0; }
int pause(void){ for(;;){ if(libk_abort_pending()) break; lk_block(); } errno = EINTR; return -1; }

/* ---- poll / select: only the console can ever become readable ---- */
static int poll_once(struct pollfd *f, nfds_t n){
  int r = 0; for(nfds_t i = 0; i < n; i++){ f[i].revents = 0; int fd = f[i].fd; if(fd < 0) continue;
    if(fd == 0){ if((f[i].events & POLLIN) && lk_con_pump()) f[i].revents |= POLLIN; if(f[i].events & POLLOUT) f[i].revents |= POLLOUT; }
    else if(fd <= 2){ if(f[i].events & POLLOUT) f[i].revents |= POLLOUT; }
    else if(fd < LK_MAXFD){ f[i].revents |= f[i].events & (POLLIN | POLLOUT); }
    else f[i].revents |= POLLNVAL;
    if(f[i].revents) r++; }
  return r;
}
int poll(struct pollfd *f, nfds_t n, int ms){
  uint64_t end = ms < 0 ? ~(uint64_t)0 : hal_now_us() + (uint64_t)ms * 1000;
  for(;;){ int r = poll_once(f, n); if(r) return r; if(ms >= 0 && hal_now_us() >= end) return 0; if(libk_abort_pending()){ errno = EINTR; return -1; } lk_block(); }
}
int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv){
  uint64_t end = tv ? hal_now_us() + (uint64_t)tv->tv_sec * 1000000 + (uint64_t)tv->tv_usec : ~(uint64_t)0; (void)ex;
  for(;;){
    int r = 0; fd_set ro, wo; FD_ZERO(&ro); FD_ZERO(&wo);
    for(int fd = 0; fd < nfds && fd < FD_SETSIZE; fd++){
      if(rd && FD_ISSET(fd, rd)){ if(fd == 0 ? lk_con_pump() : (fd >= 3)){ FD_SET(fd, &ro); r++; } }
      if(wr && FD_ISSET(fd, wr)){ FD_SET(fd, &wo); r++; }
    }
    if(r){ if(rd) *rd = ro; if(wr) *wr = wo; return r; }
    if(tv && hal_now_us() >= end){ if(rd) FD_ZERO(rd); if(wr) FD_ZERO(wr); return 0; }
    if(libk_abort_pending()){ errno = EINTR; return -1; } lk_block();
  }
}

/* ---- boot ---- */
void libk_init(void){
  libk_heap_boot(); fs_boot(); time_boot();
  libk_setenv("HOME", "/"); libk_setenv("PATH", "/bin"); libk_setenv("USER", "root"); libk_setenv("TERM", "linux"); libk_setenv("LOGL_BARE", "1");
}
