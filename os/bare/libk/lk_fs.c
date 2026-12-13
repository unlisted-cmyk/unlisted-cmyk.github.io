/* libk file system + stdio.  The files live in RAM (the persistent heap).  Paths are absolute strings; a directory is a node of its own. */
#include "lk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/types.h>
#include <time.h>
#include <limits.h>

void *lk_pmalloc(size_t n); void lk_pfree(void *p); void *lk_prealloc(void *p, size_t n);
int lk_vformat(int (*put)(void *, const char *, size_t), void *ctx, const char *fmt, va_list ap);
int lk_vscan(int (*get)(void *), void (*unget)(void *, int), void *ctx, const char *f, va_list ap);
void libk_clear_abort(void);
void lk_block(void);

typedef struct FN { char *path; int isdir, special; unsigned char *data; size_t size, cap; long long mtime; unsigned mode; } FN;
static FN **nodes; static int n_nodes, cap_nodes;
static char cwd_[512] = "/";

/* ---------------------------------------------------------------- paths */
static int norm(const char *in, char *out){      /* out: at least 1024 bytes */
  char tmp[1100]; if(!in || !*in){ errno = ENOENT; return -1; }
  if(in[0] == '/') { if(strlen(in) >= 1000){ errno = ENAMETOOLONG; return -1; } strcpy(tmp, in); }
  else { if(strlen(cwd_) + strlen(in) + 2 >= 1000){ errno = ENAMETOOLONG; return -1; } strcpy(tmp, cwd_); if(tmp[strlen(tmp) - 1] != '/') strcat(tmp, "/"); strcat(tmp, in); }
  int o = 0; out[o++] = '/'; const char *p = tmp;
  while(*p){
    while(*p == '/') p++; if(!*p) break; const char *s = p; while(*p && *p != '/') p++; size_t l = (size_t)(p - s);
    if(l == 1 && s[0] == '.') continue;
    if(l == 2 && s[0] == '.' && s[1] == '.'){ if(o > 1){ o--; while(o > 1 && out[o - 1] != '/') o--; if(o > 1) o--; } continue; }
    if(o > 1) out[o++] = '/'; memcpy(out + o, s, l); o += (int)l;
  }
  out[o] = 0; return 0;
}
static FN *fs_get(const char *abs){ for(int i = 0; i < n_nodes; i++) if(!strcmp(nodes[i]->path, abs)) return nodes[i]; return NULL; }
static void parent_of(const char *abs, char *out){ strcpy(out, abs); char *s = strrchr(out, '/'); if(s == out) out[1] = 0; else *s = 0; }
static FN *fs_new(const char *abs, int isdir, unsigned mode){
  if(strcmp(abs, "/")){ char par[1100]; parent_of(abs, par); FN *p = fs_get(par); if(!p){ errno = ENOENT; return NULL; } if(!p->isdir){ errno = ENOTDIR; return NULL; } }
  FN *f = lk_pmalloc(sizeof *f); if(!f){ errno = ENOSPC; return NULL; } memset(f, 0, sizeof *f);
  f->path = lk_pmalloc(strlen(abs) + 1); if(!f->path){ lk_pfree(f); errno = ENOSPC; return NULL; } strcpy(f->path, abs); f->isdir = isdir; f->mode = mode; f->mtime = hal_wall_s();
  if(n_nodes == cap_nodes){ int nc = cap_nodes ? cap_nodes * 2 : 256; FN **nn = lk_prealloc(nodes, (size_t)nc * sizeof *nn); if(!nn){ lk_pfree(f->path); lk_pfree(f); errno = ENOSPC; return NULL; } nodes = nn; cap_nodes = nc; }
  nodes[n_nodes++] = f; return f;
}
static void fs_del(FN *f){ for(int i = 0; i < n_nodes; i++) if(nodes[i] == f){ nodes[i] = nodes[--n_nodes]; break; } lk_pfree(f->data); lk_pfree(f->path); lk_pfree(f); }
static int fs_mkdirp(const char *abs){ char t[1100]; strcpy(t, abs); for(char *p = t + 1; ; p++){ if(*p == '/' || !*p){ char c = *p; *p = 0; if(!fs_get(t)) if(!fs_new(t, 1, 0755)) return -1; *p = c; if(!c) break; } } return 0; }
static int fs_grow(FN *f, size_t need){
  if(need <= f->cap) return 0; size_t nc = f->cap ? f->cap : 256; while(nc < need) nc *= 2;
  unsigned char *d = lk_prealloc(f->data, nc); if(!d){ errno = ENOSPC; return -1; } f->data = d; f->cap = nc; return 0;
}
void fs_boot(void){
  if(n_nodes) return; fs_new("/", 1, 0755); const char *d[] = {"/tmp", "/dev", "/etc", "/home", "/run", "/bin", "/os", NULL}; for(int i = 0; d[i]; i++) fs_new(d[i], 1, 0755);
  FN *z = fs_new("/dev/null", 0, 0666); if(z) z->special = 1; strcpy(cwd_, "/");
}

/* ---------------------------------------------------------------- tar loader / dump */
static size_t oct(const char *p, int n){ size_t v = 0; for(int i = 0; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (size_t)(p[i] - '0'); return v; }
void libk_fs_load_tar(const void *tar, size_t n){
  const unsigned char *b = tar; size_t off = 0;
  while(off + 512 <= n){
    const char *h = (const char *)b + off; if(!h[0]) break;
    char name[300]; size_t pl = strnlen(h + 345, 155); size_t nl = strnlen(h, 100); name[0] = 0; if(pl){ memcpy(name, h + 345, pl); name[pl] = '/'; memcpy(name + pl + 1, h, nl); name[pl + 1 + nl] = 0; } else { memcpy(name, h, nl); name[nl] = 0; }
    size_t sz = oct(h + 124, 12); char type = h[156]; off += 512;
    char abs[1100]; if(name[0] == '.' && name[1] == '/') memmove(name, name + 2, strlen(name + 1)); size_t L = strlen(name); while(L > 1 && name[L - 1] == '/') name[--L] = 0;
    if(!strcmp(name, ".") || !name[0]){ off += (sz + 511) & ~(size_t)511; continue; }
    abs[0] = '/'; strcpy(abs + 1, name);
    if(type == '5'){ fs_mkdirp(abs); }
    else if(type == '0' || type == 0){
      char par[1100]; parent_of(abs, par); fs_mkdirp(par); FN *f = fs_get(abs); if(!f) f = fs_new(abs, 0, (unsigned)oct(h + 100, 8) & 0777 ? (unsigned)oct(h + 100, 8) & 0777 : 0644);
      if(f && off + sz <= n && fs_grow(f, sz + 1) == 0){ memcpy(f->data, b + off, sz); f->size = sz; }
    }
    off += (sz + 511) & ~(size_t)511;
  }
}
void libk_fs_dump(void (*cb)(const char *, const void *, size_t)){ for(int i = 0; i < n_nodes; i++) if(!nodes[i]->isdir && !nodes[i]->special) cb(nodes[i]->path, nodes[i]->data, nodes[i]->size); }

/* ---------------------------------------------------------------- file descriptors */
typedef struct { FN *n; size_t pos; int flags; int used; } FD;
static FD fds[LK_MAXFD];
void lk_fs_reset(void){ for(int i = 3; i < LK_MAXFD; i++) fds[i].used = 0; strcpy(cwd_, "/"); }
static FD *fd_get(int fd){ if(fd < 3 || fd >= LK_MAXFD || !fds[fd].used){ errno = EBADF; return NULL; } return &fds[fd]; }

int open(const char *path, int flags, ...){
  va_list ap; va_start(ap, flags); unsigned mode = (flags & O_CREAT) ? va_arg(ap, unsigned) : 0; va_end(ap);
  char abs[1100]; if(norm(path, abs)) return -1; FN *f = fs_get(abs);
  if(f && (flags & O_CREAT) && (flags & O_EXCL)){ errno = EEXIST; return -1; }
  if(!f){ if(!(flags & O_CREAT)){ errno = ENOENT; return -1; } f = fs_new(abs, 0, mode & 0777 ? mode & 0777 : 0644); if(!f) return -1; }
  int acc = flags & O_ACCMODE; if(f->isdir && acc != O_RDONLY){ errno = EISDIR; return -1; }
  if((flags & O_DIRECTORY) && !f->isdir){ errno = ENOTDIR; return -1; }
  if((flags & O_TRUNC) && !f->isdir && acc != O_RDONLY){ f->size = 0; f->mtime = hal_wall_s(); }
  for(int i = 3; i < LK_MAXFD; i++) if(!fds[i].used){ fds[i].used = 1; fds[i].n = f; fds[i].pos = (flags & O_APPEND) ? f->size : 0; fds[i].flags = flags; return i; }
  errno = EMFILE; return -1;
}
void (*libk_persist_cb)(int kind, const char *path, const void *data, size_t n);
int close(int fd){ FD *d = fd_get(fd); if(!d){ if(fd >= 0 && fd < 3) return 0; return -1; } d->used = 0;
  if(libk_persist_cb && (d->flags & O_ACCMODE) != O_RDONLY && !d->n->isdir && !d->n->special) libk_persist_cb(1, d->n->path, d->n->data, d->n->size); return 0; }

/* console input: line buffered, with echo and backspace */
static char con_line[512]; static int con_len, con_pos, con_ready;
int lk_con_pump(void){          /* take every typed character that is waiting; 1 when a whole line is ready */
  while(!con_ready){
    int c = hal_getc(); if(c == -2){ con_ready = 1; con_pos = 0; break; } if(c < 0) break;
    if(c == '\r' || c == '\n'){ hal_write(1, "\n", 1); if(con_len < (int)sizeof con_line - 1) con_line[con_len++] = '\n'; con_ready = 1; con_pos = 0; }
    else if(c == 8 || c == 127){ if(con_len > 0){ con_len--; hal_write(1, "\b \b", 3); } }
    else if(c == 4){ if(con_len == 0){ con_ready = 1; con_pos = 0; } }       /* Ctrl+D: end of file */
    else if(c >= 32 && con_len < (int)sizeof con_line - 2){ con_line[con_len++] = (char)c; char ch = (char)c; hal_write(1, &ch, 1); }
  }
  return con_ready;
}
static ssize_t con_read(void *buf, size_t n){
  while(!lk_con_pump()){ if(libk_abort_pending()){ errno = EINTR; return -1; } lk_block(); }
  size_t k = 0; while(k < n && con_pos < con_len) ((char *)buf)[k++] = con_line[con_pos++];
  if(con_pos >= con_len){ con_ready = 0; con_len = con_pos = 0; } return (ssize_t)k;
}
ssize_t read(int fd, void *buf, size_t n){
  if(fd == 0) return con_read(buf, n); FD *d = fd_get(fd); if(!d) return -1; FN *f = d->n; if(f->isdir){ errno = EISDIR; return -1; } if(f->special) return 0;
  if(d->pos >= f->size) return 0; size_t k = f->size - d->pos; if(k > n) k = n; memcpy(buf, f->data + d->pos, k); d->pos += k; return (ssize_t)k;
}
ssize_t write(int fd, const void *buf, size_t n){
  if(fd == 1 || fd == 2){ hal_write(fd, buf, n); return (ssize_t)n; } FD *d = fd_get(fd); if(!d) return -1; FN *f = d->n;
  if((d->flags & O_ACCMODE) == O_RDONLY){ errno = EBADF; return -1; } if(f->special) return (ssize_t)n;
  if(d->flags & O_APPEND) d->pos = f->size;
  if(fs_grow(f, d->pos + n + 1)) return -1; if(d->pos > f->size) memset(f->data + f->size, 0, d->pos - f->size);
  memcpy(f->data + d->pos, buf, n); d->pos += n; if(d->pos > f->size) f->size = d->pos; f->mtime = hal_wall_s(); return (ssize_t)n;
}
off_t lseek(int fd, off_t off, int wh){ FD *d = fd_get(fd); if(!d){ if(fd >= 0 && fd < 3) errno = ESPIPE; return -1; } long long p = wh == SEEK_SET ? off : wh == SEEK_CUR ? (long long)d->pos + off : (long long)d->n->size + off; if(p < 0){ errno = EINVAL; return -1; } d->pos = (size_t)p; return p; }
ssize_t pread(int fd, void *b, size_t n, off_t o){ FD *d = fd_get(fd); if(!d) return -1; size_t sv = d->pos; d->pos = (size_t)o; ssize_t r = read(fd, b, n); d->pos = sv; return r; }
ssize_t pwrite(int fd, const void *b, size_t n, off_t o){ FD *d = fd_get(fd); if(!d) return -1; size_t sv = d->pos; int fl = d->flags; d->flags &= ~O_APPEND; d->pos = (size_t)o; ssize_t r = write(fd, b, n); d->pos = sv; d->flags = fl; return r; }
int ftruncate(int fd, off_t n){ FD *d = fd_get(fd); if(!d) return -1; if(fs_grow(d->n, (size_t)n + 1)) return -1; if((size_t)n > d->n->size) memset(d->n->data + d->n->size, 0, (size_t)n - d->n->size); d->n->size = (size_t)n; return 0; }
int fsync(int fd){ FD *d = fd_get(fd); if(d && libk_persist_cb && (d->flags & O_ACCMODE) != O_RDONLY && !d->n->isdir && !d->n->special) libk_persist_cb(1, d->n->path, d->n->data, d->n->size); return 0; } int fdatasync(int fd){ (void)fd; return 0; }
int isatty(int fd){ return fd >= 0 && fd < 3; } int fcntl(int fd, int c, ...){ (void)fd; (void)c; return 0; }

static void fill_stat(struct stat *st, FN *f){
  memset(st, 0, sizeof *st); st->st_mode = (f->isdir ? S_IFDIR : S_IFREG) | f->mode; st->st_size = f->isdir ? 4096 : (off_t)f->size; st->st_nlink = 1; st->st_blksize = 4096; st->st_blocks = (st->st_size + 511) / 512;
  st->st_mtime = st->st_atime = st->st_ctime = (time_t)f->mtime; st->st_ino = (ino_t)(uintptr_t)f >> 4;
}
int stat(const char *p, struct stat *st){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f){ errno = ENOENT; return -1; } fill_stat(st, f); return 0; }
int lstat(const char *p, struct stat *st){ return stat(p, st); }
int fstat(int fd, struct stat *st){ if(fd >= 0 && fd < 3){ memset(st, 0, sizeof *st); st->st_mode = S_IFCHR | 0600; return 0; } FD *d = fd_get(fd); if(!d) return -1; fill_stat(st, d->n); return 0; }
int access(const char *p, int m){ (void)m; char abs[1100]; if(norm(p, abs)) return -1; if(!fs_get(abs)){ errno = ENOENT; return -1; } return 0; }
int chmod(const char *p, mode_t m){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f){ errno = ENOENT; return -1; } f->mode = m & 0777; return 0; }
int mkdir(const char *p, mode_t m){ char abs[1100]; if(norm(p, abs)) return -1; if(fs_get(abs)){ errno = EEXIST; return -1; } return fs_new(abs, 1, m & 0777) ? 0 : -1; }
static int has_children(const char *abs){ size_t l = strlen(abs); for(int i = 0; i < n_nodes; i++){ const char *q = nodes[i]->path; if(!strncmp(q, abs, l) && (abs[l - 1] == '/' ? q[l] : q[l] == '/') && strcmp(q, abs)) return 1; } return 0; }
int rmdir(const char *p){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f){ errno = ENOENT; return -1; } if(!f->isdir){ errno = ENOTDIR; return -1; } if(!strcmp(abs, "/") || has_children(abs)){ errno = ENOTEMPTY; return -1; } fs_del(f); return 0; }
int unlink(const char *p){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f){ errno = ENOENT; return -1; } if(f->isdir){ errno = EISDIR; return -1; } for(int i = 3; i < LK_MAXFD; i++) if(fds[i].used && fds[i].n == f) fds[i].used = 0; { char sp[1100]; strcpy(sp, abs); fs_del(f); if(libk_persist_cb) libk_persist_cb(2, sp, 0, 0); } return 0; }
int remove(const char *p){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f){ errno = ENOENT; return -1; } return f->isdir ? rmdir(p) : unlink(p); }
int rename(const char *a, const char *b){
  char x[1100], y[1100]; if(norm(a, x) || norm(b, y)) return -1; FN *f = fs_get(x); if(!f){ errno = ENOENT; return -1; } if(!strcmp(x, y)) return 0;
  FN *g = fs_get(y); if(g){ if(g->isdir || f->isdir){ errno = EEXIST; return -1; } for(int i = 3; i < LK_MAXFD; i++) if(fds[i].used && fds[i].n == g) fds[i].used = 0; fs_del(g); }
  char par[1100]; parent_of(y, par); FN *pp = fs_get(par); if(!pp || !pp->isdir){ errno = ENOENT; return -1; }
  size_t lx = strlen(x), ly = strlen(y);
  for(int i = 0; i < n_nodes; i++){ FN *q = nodes[i]; if(q == f || (f->isdir && !strncmp(q->path, x, lx) && q->path[lx] == '/')){ char *np = lk_pmalloc(strlen(q->path) - lx + ly + 1); if(!np){ errno = ENOSPC; return -1; } strcpy(np, y); strcat(np, q->path + lx); lk_pfree(q->path); q->path = np; } }
  if(libk_persist_cb && !f->isdir){ libk_persist_cb(2, x, 0, 0); libk_persist_cb(1, f->path, f->data, f->size); }
  return 0;
}
int chdir(const char *p){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f || !f->isdir){ errno = f ? ENOTDIR : ENOENT; return -1; } strcpy(cwd_, abs); return 0; }
char *getcwd(char *b, size_t n){ if(!b){ b = malloc(strlen(cwd_) + 1); n = strlen(cwd_) + 1; } if(strlen(cwd_) + 1 > n){ errno = ERANGE; return NULL; } strcpy(b, cwd_); return b; }
char *realpath(const char *p, char *r){ char abs[1100]; if(norm(p, abs)) return NULL; if(!fs_get(abs)){ errno = ENOENT; return NULL; } if(!r) r = malloc(strlen(abs) + 1); strcpy(r, abs); return r; }
ssize_t readlink(const char *p, char *b, size_t n){ (void)p; (void)b; (void)n; errno = EINVAL; return -1; } int symlink(const char *a, const char *b){ (void)a; (void)b; errno = ENOSYS; return -1; }
int mknod(const char *p, mode_t m, dev_t d){ (void)p; (void)m; (void)d; errno = ENOSYS; return -1; }

/* directories */
struct KDIR { char path[1100]; int i; struct dirent de; };
DIR *opendir(const char *p){ char abs[1100]; if(norm(p, abs)) return NULL; FN *f = fs_get(abs); if(!f){ errno = ENOENT; return NULL; } if(!f->isdir){ errno = ENOTDIR; return NULL; } struct KDIR *d = malloc(sizeof *d); if(!d) return NULL; strcpy(d->path, abs); d->i = -2; return (DIR *)d; }
struct dirent *readdir(DIR *dd){
  struct KDIR *d = (struct KDIR *)dd; size_t l = strlen(d->path); const char *nm = NULL; int isdir = 1;
  if(d->i == -2){ d->i = -1; nm = "."; } else if(d->i == -1){ d->i = 0; nm = ".."; }
  else for(; d->i < n_nodes; d->i++){ FN *f = nodes[d->i]; const char *q = f->path; if(strncmp(q, d->path, l)) continue; const char *r = q + l; if(l > 1){ if(*r != '/') continue; r++; } if(!*r || strchr(r, '/')) continue; nm = r; isdir = f->isdir; d->i++; break; }
  if(!nm) return NULL; memset(&d->de, 0, sizeof d->de); strncpy(d->de.d_name, nm, sizeof d->de.d_name - 1); d->de.d_type = isdir ? DT_DIR : DT_REG; d->de.d_ino = (ino_t)(d->i + 10); d->de.d_reclen = sizeof d->de; return &d->de;
}
int closedir(DIR *d){ free(d); return 0; }

/* ---------------------------------------------------------------- stdio */
typedef struct KF { int fd, eof, err, ungot, mode; } KF;
static KF k_in = {0, 0, 0, -1, 1}, k_out = {1, 0, 0, -1, 2}, k_err = {2, 0, 0, -1, 2};
FILE *stdin = (FILE *)&k_in; FILE *stdout = (FILE *)&k_out; FILE *stderr = (FILE *)&k_err;
void lk_stdio_reset(void){ k_in.eof = k_in.err = 0; k_in.ungot = -1; k_out.eof = k_out.err = 0; k_err.eof = k_err.err = 0; con_len = con_pos = con_ready = 0; }

FILE *fopen(const char *p, const char *m){
  int fl = 0, plus = strchr(m, '+') != NULL;
  switch(m[0]){ case 'r': fl = plus ? O_RDWR : O_RDONLY; break; case 'w': fl = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC; break; case 'a': fl = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND; break; default: errno = EINVAL; return NULL; }
  int fd = open(p, fl, 0644); if(fd < 0) return NULL; KF *f = malloc(sizeof *f); if(!f){ close(fd); return NULL; } f->fd = fd; f->eof = f->err = 0; f->ungot = -1; f->mode = 0; return (FILE *)f;
}
int fclose(FILE *fp){ KF *f = (KF *)fp; if(f->fd < 3) return 0; int r = close(f->fd); free(f); return r; }
int fflush(FILE *fp){ (void)fp; return 0; }
int fileno(FILE *fp){ return ((KF *)fp)->fd; }
int feof(FILE *fp){ return ((KF *)fp)->eof; } int ferror(FILE *fp){ return ((KF *)fp)->err; } void clearerr(FILE *fp){ ((KF *)fp)->eof = ((KF *)fp)->err = 0; }
int setvbuf(FILE *f, char *b, int m, size_t n){ (void)f; (void)b; (void)m; (void)n; return 0; } void setbuf(FILE *f, char *b){ (void)f; (void)b; }
int fgetc(FILE *fp){ KF *f = (KF *)fp; if(f->ungot >= 0){ int c = f->ungot; f->ungot = -1; return c; } unsigned char c; ssize_t r = read(f->fd, &c, 1); if(r <= 0){ if(r == 0) f->eof = 1; else f->err = 1; return EOF; } return c; }
int getc(FILE *f){ return fgetc(f); } int getchar(void){ return fgetc(stdin); }
int ungetc(int c, FILE *fp){ KF *f = (KF *)fp; if(c == EOF) return EOF; f->ungot = c; f->eof = 0; return c; }
size_t fread(void *b, size_t sz, size_t n, FILE *fp){
  KF *f = (KF *)fp; size_t want = sz * n, got = 0; char *o = b; if(!want) return 0;
  if(f->ungot >= 0){ o[got++] = (char)f->ungot; f->ungot = -1; }
  while(got < want){ ssize_t r = read(f->fd, o + got, want - got); if(r <= 0){ if(r == 0) f->eof = 1; else f->err = 1; break; } got += (size_t)r; if(f->fd == 0) break; }
  return sz ? got / sz : 0;
}
size_t fwrite(const void *b, size_t sz, size_t n, FILE *fp){ KF *f = (KF *)fp; size_t t = sz * n; if(!t) return 0; ssize_t r = write(f->fd, b, t); if(r < 0){ f->err = 1; return 0; } return sz ? (size_t)r / sz : 0; }
int fputc(int c, FILE *fp){ char ch = (char)c; return fwrite(&ch, 1, 1, fp) == 1 ? (unsigned char)c : EOF; } int putc(int c, FILE *f){ return fputc(c, f); } int putchar(int c){ return fputc(c, stdout); }
int fputs(const char *s, FILE *fp){ size_t n = strlen(s); return fwrite(s, 1, n, fp) == n ? 1 : EOF; } int puts(const char *s){ fputs(s, stdout); fputc('\n', stdout); return 1; }
char *fgets(char *b, int n, FILE *fp){ int i = 0; while(i < n - 1){ int c = fgetc(fp); if(c == EOF){ if(!i) return NULL; break; } b[i++] = (char)c; if(c == '\n') break; } b[i] = 0; return b; }
int fseek(FILE *fp, long off, int wh){ KF *f = (KF *)fp; f->ungot = -1; f->eof = 0; return lseek(f->fd, off, wh) < 0 ? -1 : 0; } long ftell(FILE *fp){ KF *f = (KF *)fp; long p = (long)lseek(f->fd, 0, SEEK_CUR); return f->ungot >= 0 ? p - 1 : p; } void rewind(FILE *fp){ fseek(fp, 0, SEEK_SET); clearerr(fp); }
ssize_t __getdelim(char **lp, size_t *cap, int delim, FILE *fp){
  if(!*lp || !*cap){ *cap = 128; *lp = malloc(*cap); if(!*lp) return -1; } size_t n = 0;
  for(;;){ int c = fgetc(fp); if(c == EOF){ if(!n) return -1; break; } if(n + 2 >= *cap){ *cap *= 2; char *t = realloc(*lp, *cap); if(!t) return -1; *lp = t; } (*lp)[n++] = (char)c; if(c == delim) break; }
  (*lp)[n] = 0; return (ssize_t)n;
}
ssize_t getdelim(char **lp, size_t *cap, int d, FILE *f){ return __getdelim(lp, cap, d, f); } ssize_t getline(char **lp, size_t *cap, FILE *f){ return __getdelim(lp, cap, '\n', f); }

static int fp_put(void *c, const char *s, size_t n){ (void)c; (void)s; (void)n; return 0; }
int vfprintf(FILE *fp, const char *fmt, va_list ap){
  char buf[512]; va_list a2; va_copy(a2, ap); int r = vsnprintf(buf, sizeof buf, fmt, ap); (void)fp_put;
  if(r < (int)sizeof buf){ fwrite(buf, 1, (size_t)r, fp); } else { char *big = malloc((size_t)r + 1); if(big){ vsnprintf(big, (size_t)r + 1, fmt, a2); fwrite(big, 1, (size_t)r, fp); free(big); } }
  va_end(a2); return r;
}
int fprintf(FILE *fp, const char *fmt, ...){ va_list ap; va_start(ap, fmt); int r = vfprintf(fp, fmt, ap); va_end(ap); return r; }
int printf(const char *fmt, ...){ va_list ap; va_start(ap, fmt); int r = vfprintf(stdout, fmt, ap); va_end(ap); return r; }
int vprintf(const char *fmt, va_list ap){ return vfprintf(stdout, fmt, ap); }
void perror(const char *s){ if(s && *s){ fputs(s, stderr); fputs(": ", stderr); } fputs(strerror(errno), stderr); fputc('\n', stderr); }

static int fs_get_c(void *c){ int ch = fgetc((FILE *)c); return ch == EOF ? -1 : ch; } static void fs_unget_c(void *c, int ch){ ungetc(ch, (FILE *)c); }
int vfscanf(FILE *fp, const char *f, va_list ap){ return lk_vscan(fs_get_c, fs_unget_c, fp, f, ap); }
int fscanf(FILE *fp, const char *f, ...){ va_list ap; va_start(ap, f); int r = vfscanf(fp, f, ap); va_end(ap); return r; }
int __isoc23_fscanf(FILE *fp, const char *f, ...){ va_list ap; va_start(ap, f); int r = vfscanf(fp, f, ap); va_end(ap); return r; }
int scanf(const char *f, ...){ va_list ap; va_start(ap, f); int r = vfscanf(stdin, f, ap); va_end(ap); return r; }

/* ---- used by the kernel and the test host ---- */
int libk_fs_put(const char *p, const void *data, size_t n){
  char abs[1100]; if(norm(p, abs)) return -1; char par[1100]; parent_of(abs, par); if(fs_mkdirp(par)) return -1;
  FN *f = fs_get(abs); if(!f) f = fs_new(abs, 0, 0644); if(!f) return -1; if(fs_grow(f, n + 1)) return -1; memcpy(f->data, data, n); f->size = n; f->mtime = hal_wall_s(); return 0;
}
int libk_fs_del(const char *p){ char abs[1100]; if(norm(p, abs)) return -1; FN *f = fs_get(abs); if(!f || f->isdir) return -1; fs_del(f); return 0; }
const void *libk_fs_get(const char *p, size_t *n){ char abs[1100]; if(norm(p, abs)) return NULL; FN *f = fs_get(abs); if(!f || f->isdir) return NULL; if(n) *n = f->size; return f->data ? (const void *)f->data : (const void *)""; }
