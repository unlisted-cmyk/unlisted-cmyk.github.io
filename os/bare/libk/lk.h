/* libk: a small C library for running logl.c (the real interpreter) on bare metal.  Everything the interpreter calls in libc is implemented here:
 * memory, strings, printf/scanf, math (x87), an in-RAM file system, cooperative threads, time, and stubs for the things a bare machine does not have
 * (sockets, fork, dlopen ...).  The only hardware dependency is the HAL below, which has one implementation for the kernel and one for a Linux
 * test host (hal_linux.c) so the whole library can be tested with the interpreter's own test-suite without QEMU. */
#ifndef LK_H
#define LK_H
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

/* ---- HAL (implemented by the kernel or by hal_linux.c) ---- */
void     hal_write(int fd, const char *s, size_t n);      /* console output (fd 1 = stdout, 2 = stderr) */
int      hal_getc(void);                                  /* one typed character from the console, -1 if none yet, -2 at end of input */
uint64_t hal_now_us(void);                                /* monotonic microseconds */
long long hal_wall_s(void);                               /* seconds since 1970 (RTC) */
void     hal_idle(void);                                  /* wait for the next interrupt (hlt) */
void     hal_irq_on(void);                                /* sti: interrupts may have been left off by an exit from inside an interrupt handler */
void     hal_poweroff(void);
void     hal_reboot(void);
void     hal_heap(void **base, size_t *size);             /* the memory the library may use */
const void *hal_initfs(size_t *size);                     /* tar archive with the initial files, or NULL */
/* block device (the first ATA disk; the test host uses a file): sectors of 512 bytes */
int      hal_disk_open(uint64_t *sectors);                /* 1 if there is a disk (its size in sectors), 0 if not */
int      hal_disk_rw(int write, uint64_t lba, unsigned count, void *buf);   /* 0 = ok */

/* ---- library entry points used by the kernel / the host ---- */
void libk_init(void);                                     /* once at boot */
void libk_run_begin(void);                                /* before every program run: fresh heap, no threads */
void libk_set_exit_hook(void (*fn)(int));                 /* exit() calls it (the supervisor longjmps out of it) */
void libk_fs_load_tar(const void *tar, size_t n);         /* populate the RAM file system */
void libk_fs_dump(void (*cb)(const char *path, const void *data, size_t n));   /* for tests */
void libk_setenv(const char *k, const char *v);
void libk_abort_request(void);                            /* asynchronous: the next scheduler check ends the program (used by the F12 key) */
int  libk_abort_pending(void);
void libk_yield(void);                                    /* let other threads run (cooperative) */
void *libk_stack_alloc(size_t n);

int  libk_run(int (*fn)(void *), void *arg, size_t stack);   /* run one program (fresh heap) on its own stack; returns its exit code */
int  libk_fs_put(const char *path, const void *data, size_t n);
int  libk_fs_del(const char *path);                       /* remove a file without telling the persistence hook */
/* persistence: the RAM file system calls this after a writable file is closed (kind 1), or after a file is removed (kind 2) */
extern void (*libk_persist_cb)(int kind, const char *path, const void *data, size_t n);
int  libk_store_mount(void);                              /* restore the saved files from the disk and start saving; <0 = no usable disk */
const void *libk_fs_get(const char *path, size_t *n);
void *lk_pmalloc(size_t n); void lk_pfree(void *p);
void libk_clear_abort(void);
#define LK_MAXFD 64
#endif
