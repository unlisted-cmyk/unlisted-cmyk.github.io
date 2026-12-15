/* logl.c - Interpreter for the Log language family (Log-, Log+, Log++, LogAll), written in C.
 * Portable: Linux, macOS and Windows (MinGW-w64).
 * REAL hardware access (only with --hw, Linux only):
 *   Reg:Map/Read/Write/Set/Clear/Toggle/Unmap  memory-mapped registers (/dev/mem, /dev/gpiomem)
 *   Port:In / Port:Out                         x86 I/O ports (iopl)
 *   Pin                                        real GPIO (Raspberry Pi 0-4 via /dev/gpiomem)
 *   Mem:Load / Mem:Dump                        load/dump real files to the emulated RAM
 *   Host:Read/Write/Append/Size/Delete/List/Exists/Mkdir  real files
 *   Host:Copy/Move/Lines/WriteLines/Stat/IsDir/Rmdir/Cwd/SaveJson/LoadJson  (v2.0) more file tools
 *   G3D v2: cylinder/cone/plane/diamond, z-buffer, OBJ Load/Save, Pick, Project, Orbit, Grid ...
 *   UI v2: TextArea (code editor), Dropdown, List, Progress, Title, Separator, Break
 *   Mem v2: Find, Cmp, Hash, Swap, ReadText, bit ops;  Math: popcount, clz, ctz, wrap/sext, clamp, lerp
 * v2.1 (part 1A): permissions (--allow-disk/--allow-pins/--allow-net/--allow-all), files confined to --root unless
 *   --allow-disk, shortcuts x += 1 (-= *= /=), Switch/Case/Default.
 * Build Linux:    gcc -O2 -static -o logl logl.c -lm -lpthread
 * Build Windows:  gcc -O2 -static -o logl.exe logl.c -lm -lpthread -lws2_32   (MinGW-w64 / MSYS2)
 * Usage:     logl program.log+ [--check] [--hw] [--root DIR] [--png out.png] [--repl]
 *            logl            (no arguments opens the REPL)
 */
#define _GNU_SOURCE
#define _USE_MATH_DEFINES
#ifdef _WIN32
  #define __USE_MINGW_ANSI_STDIO 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdarg.h>
#include <math.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/time.h>
/* v2.1: on Windows (MinGW) the C runtime's longjmp crashes with a segmentation fault (it tries to unwind the stack),
 * which killed every program that raised an error. Use GCC's own setjmp/longjmp there: they do not go through the runtime.
 * LG_BUILTIN_JMP lets the same code be tested on Linux (gcc -DLG_BUILTIN_JMP). */
#if (defined(_WIN32) || defined(LG_BUILTIN_JMP)) && defined(__GNUC__)
  typedef void *lg_jmp_buf[5];
  #define jmp_buf lg_jmp_buf
  #undef setjmp
  #define setjmp(b) __builtin_setjmp(b)
  #define longjmp(b, v) __builtin_longjmp((b), 1)
#endif
#include <pthread.h>
#include <sched.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  #include <io.h>
  #include <direct.h>
  #include <process.h>
  #define usleep(us) Sleep(((us) + 999) / 1000)
  #define isatty _isatty
  #define getcwd _getcwd
  #define getpid _getpid
  #define mkdir(p, m) _mkdir(p)
  #define popen _popen
  #define pclose _pclose
  #ifndef S_ISREG
  #define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
  #endif
  #ifndef S_ISDIR
  #define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
  #endif
  /* getline propio para no depender de la version de MinGW */
  static ssize_t getline_w(char **lp, size_t *cap, FILE *f){
    size_t n = 0; int c;
    if(!*lp || !*cap){ *cap = 128; *lp = (char *)malloc(*cap); if(!*lp) return -1; }
    while((c = fgetc(f)) != EOF){
      if(n + 2 > *cap){ *cap *= 2; char *t = (char *)realloc(*lp, *cap); if(!t) return -1; *lp = t; }
      (*lp)[n++] = (char)c; if(c == '\n') break;
    }
    if(!n) return -1;
    (*lp)[n] = 0; return (ssize_t)n;
  }
  #define getline getline_w
#else
  #include <unistd.h>
  #include <sys/mman.h>
  #include <sys/ioctl.h>
  #include <sys/syscall.h>
  #include <sys/utsname.h>
  #include <sys/resource.h>
  #include <sys/wait.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <netdb.h>
  #ifdef __APPLE__
    #include <sys/sysctl.h>
    #include <mach-o/dyld.h>
  #endif
#endif

#ifdef _WIN32
  typedef SOCKET sock_t;
  #define SOCK_BAD INVALID_SOCKET
  #define sclose closesocket
#else
  typedef int sock_t;
  #define SOCK_BAD (-1)
  #define sclose close
#endif

#if defined(__x86_64__) || defined(__i386__)
  #include <cpuid.h>
  #include <x86intrin.h>
#endif

#define LOGL_VERSION "2.5"

typedef long long ll;
typedef unsigned long long ull;

/* ---------------------------------------------------------------- utilidades */
static void *xm(size_t n){ void *p = malloc(n ? n : 1); if(!p){ fputs("out of memory\n", stderr); exit(3); } return p; }
static void *xr(void *p, size_t n){ p = realloc(p, n ? n : 1); if(!p){ fputs("out of memory\n", stderr); exit(3); } return p; }
static char *xsn(const char *s, size_t n){ char *p = xm(n + 1); memcpy(p, s, n); p[n] = 0; return p; }
static char *xs(const char *s){ return xsn(s, strlen(s)); }
static char *strip_n(const char *s, size_t n){
  while(n && isspace((unsigned char)*s)){ s++; n--; }
  while(n && isspace((unsigned char)s[n-1])) n--;
  return xsn(s, n);
}
static char *strip_dup(const char *s){ return strip_n(s, strlen(s)); }
static char *lowerdup(const char *s){ char *p = xs(s); for(char *q = p; *q; q++) *q = tolower((unsigned char)*q); return p; }

typedef struct { char *s; int n, cap; } Buf;
static void bcat(Buf *b, const char *s, int n){
  if(b->n + n + 1 > b->cap){ b->cap = (b->n + n + 1) * 2; b->s = xr(b->s, b->cap); }
  memcpy(b->s + b->n, s, n); b->n += n; b->s[b->n] = 0;
}
static void bs(Buf *b, const char *s){ bcat(b, s, (int)strlen(s)); }
static void bc(Buf *b, char c){ bcat(b, &c, 1); }
static char *btake(Buf *b){ return b->s ? b->s : xs(""); }

typedef struct { char **v; int n, cap; } SV;
static void svp(SV *s, char *x){ if(s->n == s->cap){ s->cap = s->cap ? s->cap * 2 : 4; s->v = xr(s->v, s->cap * sizeof(char *)); } s->v[s->n++] = x; }

/* rutas estilo posixpath */
static char *normpath(const char *p){
  if(!*p) return xs(".");
  int ab = p[0] == '/';
  char *cp = xs(p), **seg = xm(sizeof(char *) * (strlen(p) + 2)); int n = 0;
  for(char *t = cp; ; ){
    char *e = strchr(t, '/'); if(e) *e = 0;
    if(*t && strcmp(t, ".")){
      if(!strcmp(t, "..")){ if(n && strcmp(seg[n-1], "..")) n--; else if(!ab) seg[n++] = t; }
      else seg[n++] = t;
    }
    if(!e) break; t = e + 1;
  }
  Buf b = {0}; if(ab) bc(&b, '/');
  for(int i = 0; i < n; i++){ if(i) bc(&b, '/'); bs(&b, seg[i]); }
  char *r = b.n ? btake(&b) : xs(ab ? "/" : ".");
  free(cp); free(seg); return r;
}
static char *pjoin(const char *a, const char *b){
  if(b[0] == '/' || !*a || (isalpha((unsigned char)b[0]) && b[1] == ':')) return xs(b);
  Buf r = {0}; bs(&r, a); if(a[strlen(a)-1] != '/') bc(&r, '/'); bs(&r, b); return btake(&r);
}
static char *pdirname(const char *p){
  const char *s = strrchr(p, '/'); if(!s) return xs("");
  const char *e = s; while(e > p && e[-1] == '/') e--;
  return e == p ? xs("/") : xsn(p, e - p);
}
static void fixslash(char *s){ for(; s && *s; s++) if(*s == '\\') *s = '/'; }

static char *readfile(const char *p, size_t *len){
  FILE *f = fopen(p, "rb"); if(!f) return NULL;
  Buf b = {0}; char t[8192]; size_t n;
  while((n = fread(t, 1, sizeof t, f)) > 0) bcat(&b, t, (int)n);
  fclose(f); if(len) *len = b.n; return btake(&b);
}
static int writefile(const char *p, const char *d, size_t n, const char *mode){
  FILE *f = fopen(p, mode); if(!f) return -1;
  fwrite(d, 1, n, f); fclose(f); return 0;
}

/* ---------------------------------------------------------------- valores */
enum { T_UND, T_BOOL, T_NUM, T_STR, T_LIST, T_DICT, T_FN };
typedef struct { int t; union { double n; void *p; } u; } Val;
typedef struct { int rc, len; char s[1]; } Str;
typedef struct { int rc, n, cap; Val *a; } List;
typedef struct { int rc, n, cap; char **k; Val *v; signed char *ty; } Dict;
#define SP(v) ((Str *)(v).u.p)
#define LP(v) ((List *)(v).u.p)
#define DP(v) ((Dict *)(v).u.p)
#define CSTR(v) (SP(v)->s)

static Val Vu(void){ Val v; v.t = T_UND; v.u.n = 0; return v; }
static Val Vn(double d){ Val v; v.t = T_NUM; v.u.n = d; return v; }
static Val Vb(int b){ Val v; v.t = T_BOOL; v.u.n = b ? 1 : 0; return v; }
static Val Vsn(const char *s, int n){ Str *p = xm(sizeof(Str) + n); p->rc = 1; p->len = n; memcpy(p->s, s, n); p->s[n] = 0; Val v; v.t = T_STR; v.u.p = p; return v; }
static Val Vs(const char *s){ return Vsn(s, (int)strlen(s)); }
static Val Vl(void){ List *l = calloc(1, sizeof *l); l->rc = 1; Val v; v.t = T_LIST; v.u.p = l; return v; }
static Val Vd(void){ Dict *d = calloc(1, sizeof *d); d->rc = 1; Val v; v.t = T_DICT; v.u.p = d; return v; }
static Val Vf(int i){ Val v; v.t = T_FN; v.u.n = i; return v; }
static int isobj(Val v){ return v.t >= T_STR && v.t <= T_DICT; }
static Val vref(Val v){ if(isobj(v)) (*(int *)v.u.p)++; return v; }
static void vdrop(Val v){
  if(!isobj(v)) return;
  if(--*(int *)v.u.p > 0) return;
  if(v.t == T_LIST){ List *l = LP(v); for(int i = 0; i < l->n; i++) vdrop(l->a[i]); free(l->a); }
  else if(v.t == T_DICT){ Dict *d = DP(v); for(int i = 0; i < d->n; i++){ free(d->k[i]); vdrop(d->v[i]); } free(d->k); free(d->v); free(d->ty); }
  free(v.u.p);
}
static void lpush(List *l, Val v){ if(l->n == l->cap){ l->cap = l->cap ? l->cap * 2 : 8; l->a = xr(l->a, l->cap * sizeof(Val)); } l->a[l->n++] = v; }
static int dfind(Dict *d, const char *k){ for(int i = 0; i < d->n; i++) if(!strcmp(d->k[i], k)) return i; return -1; }
static Val *dget(Dict *d, const char *k){ int i = dfind(d, k); return i < 0 ? NULL : &d->v[i]; }
/* v2.2 bytecode: g_epoch changes whenever a dictionary gains or loses a key or a scope is created/destroyed; the VM's inline variable caches
 * (Scope*, Dict*, index) are only trusted while the epoch is the same (all of this runs under the GIL). */
static unsigned long long g_epoch = 1;
static int dset(Dict *d, const char *k, Val v){ /* toma posesion de v */
  int i = dfind(d, k);
  if(i >= 0){ vdrop(d->v[i]); d->v[i] = v; return i; }
  g_epoch++;
  if(d->n == d->cap){ d->cap = d->cap ? d->cap * 2 : 8; d->k = xr(d->k, d->cap * sizeof(char *)); d->v = xr(d->v, d->cap * sizeof(Val)); d->ty = xr(d->ty, d->cap); }
  d->k[d->n] = xs(k); d->v[d->n] = v; d->ty[d->n] = -1; return d->n++;
}
static void dremove(Dict *d, const char *k){
  int i = dfind(d, k); if(i < 0) return;
  g_epoch++;
  free(d->k[i]); vdrop(d->v[i]);
  for(int j = i; j < d->n - 1; j++){ d->k[j] = d->k[j+1]; d->v[j] = d->v[j+1]; d->ty[j] = d->ty[j+1]; }
  d->n--;
}

/* ---------------------------------------------------------------- hilo / errores */
typedef struct Scope Scope;
typedef struct Task Task;
typedef struct Stmt Stmt;
typedef struct { jmp_buf *jb; char err[1024]; Scope *cur; int depth, tick; Task *task; Val retv; } Th;
#ifdef LOGL_BARE   /* bare metal: threads are cooperative and libk swaps this pointer when it switches threads (no TLS segment on the bare machine) */
static Th *T; void *logl_tls_get(void){ return T; } void logl_tls_set(void *v){ T = (Th *)v; }
#else
static __thread Th *T;
#endif
static pthread_mutex_t GIL = PTHREAD_MUTEX_INITIALIZER;
static int nthreads = 0;

static void lerr(const char *f, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void lerr(const char *f, ...){
  va_list a; va_start(a, f); vsnprintf(T->err, sizeof T->err, f, a); va_end(a);
  longjmp(*T->jb, 1);
}

/* ---------------------------------------------------------------- conversiones */
static void fmtnum(Buf *b, double v){
  if(v != v){ bs(b, "NaN"); return; }
  if(isinf(v)){ bs(b, v > 0 ? "Infinity" : "-Infinity"); return; }
  char t[64];
  if(v == floor(v) && fabs(v) < 1e21){ if(v == 0) v = 0; snprintf(t, sizeof t, "%.0f", v); bs(b, t); return; }
  for(int p = 1; p <= 17; p++){ snprintf(t, sizeof t, "%.*g", p, v); if(strtod(t, NULL) == v) break; }
  bs(b, t);
}
static void jbuf(Buf *b, Val v){
  switch(v.t){
  case T_UND: bs(b, "undefined"); break;
  case T_BOOL: bs(b, v.u.n ? "true" : "false"); break;
  case T_NUM: fmtnum(b, v.u.n); break;
  case T_STR: bcat(b, CSTR(v), SP(v)->len); break;
  case T_LIST: { List *l = LP(v); for(int i = 0; i < l->n; i++){ if(i) bc(b, ','); jbuf(b, l->a[i]); } break; }
  case T_DICT: bs(b, "[object Object]"); break;
  default: bs(b, "function");
  }
}
static char *jstr(Val v){ Buf b = {0}; jbuf(&b, v); return btake(&b); }
static int truthy(Val v){
  switch(v.t){
  case T_UND: return 0;
  case T_BOOL: case T_NUM: return v.u.n == v.u.n && v.u.n != 0;
  case T_STR: return SP(v)->len > 0;
  default: return 1;
  }
}
static double tonumok(Val v, int *ok){
  *ok = 1;
  if(v.t == T_NUM || v.t == T_BOOL) return v.u.n;
  if(v.t == T_STR){
    const char *s = CSTR(v); char *e; while(isspace((unsigned char)*s)) s++;
    if(*s){ double d = strtod(s, &e); while(isspace((unsigned char)*e)) e++; if(!*e) return d; }
  }
  *ok = 0; return NAN;
}
static double tonum(Val v){ int ok; return tonumok(v, &ok); }
static ll dint(double d){ if(d != d || isinf(d)) return 0; if(d > 9.2e18) d = 9.2e18; if(d < -9.2e18) d = -9.2e18; return (ll)d; }
static ll toint(Val v){ return dint(tonum(v)); }
static ll i32v(ll x){ return (ll)(int32_t)(uint32_t)(ull)x; }

static const char *TYP[] = {"u8", "u16", "u32", "i32", "f32", "f64", "str"};
static int typidx(const char *s){ for(int i = 0; i < 7; i++) if(!strcasecmp(s, TYP[i])) return i; return -1; }
static Val cv(int t, Val v){ /* consume v */
  if(t < 0 || v.t == T_LIST || v.t == T_DICT) return v;   /* typed variables keep whole lists and dictionaries (their elements are typed) */
  Val r; int ok;
  switch(t){
  case 0: r = Vn((double)(toint(v) & 255)); break;
  case 1: r = Vn((double)(toint(v) & 65535)); break;
  case 2: r = Vn((double)(toint(v) & 0xFFFFFFFFLL)); break;
  case 3: r = Vn((double)i32v(toint(v))); break;
  case 4: { double d = tonumok(v, &ok); if(!ok) lerr("Cannot convert to number"); r = Vn((double)(float)d); break; }
  case 5: { double d = tonumok(v, &ok); if(!ok) lerr("Cannot convert to number"); r = Vn(d); break; }
  default: { char *s = jstr(v); int n = (int)strlen(s); if(n > 65535) n = 65535; r = Vsn(s, n); free(s); }
  }
  vdrop(v); return r;
}
static int veq(Val a, Val b){
  int an = a.t == T_NUM || a.t == T_BOOL, bn = b.t == T_NUM || b.t == T_BOOL;
  if(an && bn) return a.u.n == b.u.n;
  if(a.t != b.t) return 0;
  switch(a.t){
  case T_UND: return 1;
  case T_STR: return SP(a)->len == SP(b)->len && !memcmp(CSTR(a), CSTR(b), SP(a)->len);
  case T_LIST: { List *x = LP(a), *y = LP(b); if(x == y) return 1; if(x->n != y->n) return 0;
    for(int i = 0; i < x->n; i++) if(!veq(x->a[i], y->a[i])) return 0; return 1; }
  case T_DICT: return a.u.p == b.u.p;
  default: return a.u.n == b.u.n;
  }
}

/* ---------------------------------------------------------------- JSON minimo */
static const char *jp; static int jperr;
static void jws(void){ while(isspace((unsigned char)*jp)) jp++; }
static Val jval(int depth);
static void utf8(Buf *b, unsigned c){
  if(c < 0x80) bc(b, c);
  else if(c < 0x800){ bc(b, 0xC0 | (c >> 6)); bc(b, 0x80 | (c & 63)); }
  else { bc(b, 0xE0 | (c >> 12)); bc(b, 0x80 | ((c >> 6) & 63)); bc(b, 0x80 | (c & 63)); }
}
static char *jstring(void){
  Buf b = {0}; jp++;
  while(*jp && *jp != '"'){
    if(*jp == '\\'){ jp++;
      switch(*jp){ case 'n': bc(&b, '\n'); break; case 't': bc(&b, '\t'); break; case 'r': bc(&b, '\r'); break;
        case 'b': bc(&b, '\b'); break; case 'f': bc(&b, '\f'); break;
        case 'u': { unsigned c = 0; for(int i = 1; i <= 4; i++){ if(!isxdigit((unsigned char)jp[i])){ jperr = 1; return btake(&b); } c = c * 16 + (isdigit((unsigned char)jp[i]) ? jp[i] - '0' : (tolower(jp[i]) - 'a' + 10)); } utf8(&b, c); jp += 4; break; }
        case 0: jperr = 1; return btake(&b);
        default: bc(&b, *jp); }
      jp++;
    } else bc(&b, *jp++);
  }
  if(*jp != '"') jperr = 1; else jp++;
  return btake(&b);
}
static Val jval(int depth){
  jws();
  if(depth > 64){ jperr = 1; return Vu(); }
  if(*jp == '"'){ char *s = jstring(); Val v = Vs(s); free(s); return v; }
  if(*jp == '{'){
    Val d = Vd(); jp++; jws();
    if(*jp == '}'){ jp++; return d; }
    for(;;){
      jws(); if(*jp != '"'){ jperr = 1; return d; }
      char *k = jstring(); jws(); if(*jp != ':'){ jperr = 1; free(k); return d; } jp++;
      dset(DP(d), k, jval(depth + 1)); free(k); if(jperr) return d; jws();
      if(*jp == ','){ jp++; continue; } if(*jp == '}'){ jp++; return d; } jperr = 1; return d;
    }
  }
  if(*jp == '['){
    Val l = Vl(); jp++; jws();
    if(*jp == ']'){ jp++; return l; }
    for(;;){
      lpush(LP(l), jval(depth + 1)); if(jperr) return l; jws();
      if(*jp == ','){ jp++; continue; } if(*jp == ']'){ jp++; return l; } jperr = 1; return l;
    }
  }
  if(!strncmp(jp, "true", 4)){ jp += 4; return Vb(1); }
  if(!strncmp(jp, "false", 5)){ jp += 5; return Vb(0); }
  if(!strncmp(jp, "null", 4)){ jp += 4; return Vu(); }
  if(!strncmp(jp, "NaN", 3)){ jp += 3; return Vn(NAN); }
  if(!strncmp(jp, "Infinity", 8)){ jp += 8; return Vn(INFINITY); }
  if(!strncmp(jp, "-Infinity", 9)){ jp += 9; return Vn(-INFINITY); }
  char *e; double d = strtod(jp, &e);
  if(e == jp){ jperr = 1; return Vu(); }
  jp = e; return Vn(d);
}
static Val jparse(const char *s, int *err){ jp = s; jperr = 0; Val v = jval(0); jws(); if(*jp) jperr = 1; *err = jperr; return v; }
static void jdump(Buf *b, Val v){
  switch(v.t){
  case T_UND: bs(b, "null"); break;
  case T_BOOL: bs(b, v.u.n ? "true" : "false"); break;
  case T_NUM: fmtnum(b, v.u.n); break;
  case T_STR: { bc(b, '"'); for(int i = 0; i < SP(v)->len; i++){ unsigned char c = CSTR(v)[i];
      if(c == '"' || c == '\\'){ bc(b, '\\'); bc(b, c); } else if(c == '\n') bs(b, "\\n"); else if(c == '\t') bs(b, "\\t"); else if(c == '\r') bs(b, "\\r");
      else if(c < 32){ char t[8]; snprintf(t, sizeof t, "\\u%04x", c); bs(b, t); } else bc(b, c); }
    bc(b, '"'); break; }
  case T_LIST: { bc(b, '['); for(int i = 0; i < LP(v)->n; i++){ if(i) bc(b, ','); jdump(b, LP(v)->a[i]); } bc(b, ']'); break; }
  case T_DICT: { Dict *d = DP(v); bc(b, '{'); for(int i = 0; i < d->n; i++){ if(i) bc(b, ','); jdump(b, Vs(d->k[i])); bc(b, ':'); jdump(b, d->v[i]); } bc(b, '}'); break; }
  default: bs(b, "null");
  }
}

/* ---------------------------------------------------------------- ambitos */
typedef struct { char *name; Stmt *x; Scope *sc; } Fn;
struct Scope { int rc; Dict *v; Scope *p; Fn *fns; int nfn, cfn; int xd; };

static Scope *scope_new(Scope *parent){
  Scope *s = calloc(1, sizeof *s); s->rc = 1; Val d = Vd(); s->v = DP(d); s->p = parent;
  if(parent) parent->rc++;
  g_epoch++;
  return s;
}
static void scope_ref(Scope *s){ s->rc++; }
static void scope_unref(Scope *s){
  if(--s->rc > 0) return;
  g_epoch++;
  Val d; d.t = T_DICT; d.u.p = s->v; vdrop(d);
  for(int i = 0; i < s->nfn; i++) free(s->fns[i].name);
  free(s->fns);
  if(s->p) scope_unref(s->p);
  free(s);
}
static Scope *stop_(Scope *s){ while(s->p) s = s->p; return s; }
static Val *slookup(Scope *s, const char *n, Dict **dd, int *ix){
  for(; s; s = s->p){ int i = dfind(s->v, n); if(i >= 0){ if(dd) *dd = s->v; if(ix) *ix = i; return &s->v->v[i]; } }
  return NULL;
}
static int shas(Scope *s, const char *n){ return slookup(s, n, NULL, NULL) != NULL; }
static Val sget(Scope *s, const char *n){ Val *p = slookup(s, n, NULL, NULL); if(!p) lerr("Undeclared variable: %s", n); return vref(*p); }
static int sty(Scope *s, const char *n){ Dict *d; int i; if(!slookup(s, n, &d, &i)) return -1; return d->ty[i]; }
static void sdecl(Scope *s, const char *n, Val v, int ty){ int i = dset(s->v, n, v); s->v->ty[i] = ty; }
static void ssetv(Scope *s, const char *n, Val v){ /* consume v */
  Dict *d; int i; if(!slookup(s, n, &d, &i)){ vdrop(v); lerr("Undeclared variable: %s", n); }
  Val nv = cv(d->ty[i], v); vdrop(d->v[i]); d->v[i] = nv;
}
static void fn_set(Scope *top, const char *name, Stmt *x, Scope *sc){
  for(int i = 0; i < top->nfn; i++) if(!strcmp(top->fns[i].name, name)){ top->fns[i].x = x; top->fns[i].sc = sc; return; }
  if(top->nfn == top->cfn){ top->cfn = top->cfn ? top->cfn * 2 : 8; top->fns = xr(top->fns, top->cfn * sizeof(Fn)); }
  top->fns[top->nfn].name = xs(name); top->fns[top->nfn].x = x; top->fns[top->nfn].sc = sc; top->nfn++;
}
static Fn *fn_get(Scope *top, const char *name){ for(int i = 0; i < top->nfn; i++) if(!strcmp(top->fns[i].name, name)) return &top->fns[i]; return NULL; }

/* ---------------------------------------------------------------- expresiones: tokens */
typedef struct { char k; double n; char *s; } Tok;
static const char *OPN[] = {"??","||","&&","|","^","&","==","!=","===","!==","<",">","<=",">=","<<",">>",">>>","+","-","*","/","%","**"};
static const int OPP[] = {1,2,3,4,5,6,7,7,7,7,8,8,8,8,9,9,9,10,10,11,11,11,12};
enum { O_NC,O_OR,O_AND,O_BOR,O_XOR,O_BAND,O_EQ,O_NE,O_SEQ,O_SNE,O_LT,O_GT,O_LE,O_GE,O_SHL,O_SHR,O_USHR,O_ADD,O_SUB,O_MUL,O_DIV,O_MOD,O_POW, O_COUNT };
static int binidx(const char *s){ for(int i = 0; i < O_COUNT; i++) if(!strcmp(OPN[i], s)) return i; return -1; }

static Tok *tokenize(const char *src, int *cnt){
  Tok *t = NULL; int n = 0, cap = 0;
  size_t len = strlen(src); while(len && isspace((unsigned char)src[len-1])) len--;
  const char *p = src, *end = src + len;
#define PUSHT(K, N, S) do{ if(n == cap){ cap = cap ? cap * 2 : 16; t = xr(t, cap * sizeof(Tok)); } t[n].k = (K); t[n].n = (N); t[n].s = (S); n++; }while(0)
  for(;;){
    while(p < end && isspace((unsigned char)*p)) p++;
    if(p >= end) break;
    if(p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && isxdigit((unsigned char)p[2])){
      char *e; double d = (double)strtoull(p, &e, 16); PUSHT('n', d, NULL); p = e; continue;
    }
    if(isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))){
      const char *q = p; while(isdigit((unsigned char)*q)) q++;
      if(*q == '.'){ q++; while(isdigit((unsigned char)*q)) q++; }
      if(*q == 'e' || *q == 'E'){ const char *r = q + 1; if(*r == '+' || *r == '-') r++; if(isdigit((unsigned char)*r)){ while(isdigit((unsigned char)*r)) r++; q = r; } }
      char *tmp = xsn(p, q - p); double d = strtod(tmp, NULL); free(tmp); PUSHT('n', d, NULL); p = q; continue;
    }
    if(*p == '"' || *p == '\''){
      char qc = *p++; Buf b = {0};
      while(p < end && *p != qc){
        if(*p == '\\' && p + 1 < end){ p++; bc(&b, *p == 'n' ? '\n' : *p == 't' ? '\t' : *p); p++; }
        else bc(&b, *p++);
      }
      if(p >= end){ free(b.s); lerr("Invalid expression: %s", src); }
      p++; PUSHT('s', 0, btake(&b)); continue;
    }
    if(isalpha((unsigned char)*p) || *p == '_' || *p == '$'){
      const char *q = p; while(isalnum((unsigned char)*q) || *q == '_' || *q == '$') q++;
      PUSHT('i', 0, xsn(p, q - p)); p = q; continue;
    }
    static const char *o3[] = {">>>", "===", "!=="}, *o2[] = {"**","&&","||","??","<<",">>","==","!=","<=",">="};
    int found = 0;
    for(int i = 0; i < 3 && !found; i++) if(!strncmp(p, o3[i], 3)){ PUSHT('o', 0, xs(o3[i])); p += 3; found = 1; }
    for(int i = 0; i < 10 && !found; i++) if(!strncmp(p, o2[i], 2)){ PUSHT('o', 0, xs(o2[i])); p += 2; found = 1; }
    if(found) continue;
    if(strchr("-+*/%<>=!&|^~?:.,()[]", *p)){ PUSHT('o', 0, xsn(p, 1)); p++; continue; }
    lerr("Invalid expression: unexpected character '%c'", *p);
  }
  *cnt = n; return t;
}

/* ---------------------------------------------------------------- expresiones: parser */
typedef struct Node { char k; int op; double n; char *s; struct Node *a, *b, *c, **args; int na; } Node;
typedef struct { Tok *t; int n, i; } PS;
static Tok EOFT = {0, 0, NULL};
static Tok *pk(PS *p){ return p->i < p->n ? &p->t[p->i] : &EOFT; }
static Tok *nx(PS *p){ Tok *t = pk(p); p->i++; return t; }
static int isop(Tok *t, const char *o){ return t->k == 'o' && !strcmp(t->s, o); }
static void eat(PS *p, const char *o){ if(!isop(nx(p), o)) lerr("Invalid expression: expected %s", o); }
static Node *mk(char k){ Node *n = calloc(1, sizeof *n); n->k = k; return n; }
static Node *pexpr(PS *p);
static Node *pprim(PS *p){
  Tok *t = nx(p); Node *n;
  if(t->k == 'n'){ n = mk('n'); n->n = t->n; return n; }
  if(t->k == 's'){ n = mk('s'); n->s = t->s; return n; }
  if(t->k == 'i'){ n = mk('i'); n->s = t->s; return n; }
  if(isop(t, "(")){ n = pexpr(p); eat(p, ")"); return n; }
  if(isop(t, "[")){
    n = mk('A');
    while(!isop(pk(p), "]")){ n->args = xr(n->args, (n->na + 1) * sizeof(Node *)); n->args[n->na++] = pexpr(p); if(isop(pk(p), ",")) nx(p); }
    eat(p, "]"); return n;
  }
  lerr("Invalid expression");
}
static Node *ppost(PS *p){
  Node *e = pprim(p);
  for(;;){
    if(isop(pk(p), ".")){
      nx(p); Tok *t = nx(p); if(t->k != 'i') lerr("Invalid expression");
      Node *n = mk('.'); n->a = e; n->s = t->s; e = n;
    } else if(isop(pk(p), "[")){
      nx(p); Node *n = mk('['); n->a = e; n->b = pexpr(p); eat(p, "]"); e = n;
    } else if(isop(pk(p), "(")){
      nx(p); Node *n = mk('C'); n->a = e;
      while(!isop(pk(p), ")")){ n->args = xr(n->args, (n->na + 1) * sizeof(Node *)); n->args[n->na++] = pexpr(p); if(isop(pk(p), ",")) nx(p); }
      eat(p, ")"); e = n;
    } else return e;
  }
}
static Node *pun(PS *p){
  Tok *t = pk(p);
  if(t->k == 'o' && t->s[1] == 0 && strchr("-+!~", t->s[0])){ nx(p); Node *n = mk('u'); n->op = t->s[0]; n->a = pun(p); return n; }
  return ppost(p);
}
static Node *pbin(PS *p, int mp){
  Node *l = pun(p);
  for(;;){
    Tok *t = pk(p); int o;
    if(t->k != 'o' || (o = binidx(t->s)) < 0 || OPP[o] <= mp) return l;
    nx(p); Node *r = pbin(p, o == O_POW ? OPP[o] - 1 : OPP[o]);
    Node *n = mk('B'); n->op = o; n->a = l; n->b = r; l = n;
  }
}
static Node *pexpr(PS *p){
  Node *c = pbin(p, 0);
  if(isop(pk(p), "?")){ nx(p); Node *n = mk('?'); n->a = c; n->b = pexpr(p); eat(p, ":"); n->c = pexpr(p); return n; }
  return c;
}
typedef struct { char *key; Node *n; } CE;
static CE *cache; static int ccap, ccnt;
static unsigned hstr(const char *s){ unsigned h = 5381; while(*s) h = h * 33 + (unsigned char)*s++; return h; }
static void cput(const char *k, Node *n);
static void cgrow(void){
  CE *old = cache; int oc = ccap; ccap = ccap ? ccap * 2 : 256; cache = calloc(ccap, sizeof(CE)); ccnt = 0;
  for(int i = 0; i < oc; i++) if(old[i].key) cput(old[i].key, old[i].n);
  free(old);
}
static void cput(const char *k, Node *n){
  if((ccnt + 1) * 2 > ccap) cgrow();
  unsigned i = hstr(k) & (ccap - 1);
  while(cache[i].key) i = (i + 1) & (ccap - 1);
  cache[i].key = (char *)k; cache[i].n = n; ccnt++;
}
static Node *compile(const char *e){
  if(ccap){ unsigned i = hstr(e) & (ccap - 1); while(cache[i].key){ if(!strcmp(cache[i].key, e)) return cache[i].n; i = (i + 1) & (ccap - 1); } }
  int n; Tok *t = tokenize(e, &n); PS p = {t, n, 0};
  Node *r = pexpr(&p); cput(xs(e), r); return r;
}

/* ---------------------------------------------------------------- Math */
enum { F_abs, F_floor, F_ceil, F_round, F_trunc, F_sqrt, F_pow, F_min, F_max, F_sin, F_cos, F_tan, F_asin, F_acos, F_atan, F_atan2, F_exp, F_log, F_log2, F_log10, F_hypot, F_random, F_fround, F_sign, F_cbrt, F_rnd, F_fix, F_hex, F_bit, F_lo32, F_hi32, F_rol, F_ror, F_bswap, F_popcount, F_clz, F_ctz, F_wrap8, F_wrap16, F_wrap32, F_sext8, F_sext16, F_sext32, F_bswap16, F_clamp, F_lerp, F_pin, F_fcc, F_COUNT };
static const char *FNN[] = {"abs","floor","ceil","round","trunc","sqrt","pow","min","max","sin","cos","tan","asin","acos","atan","atan2","exp","log","log2","log10","hypot","random","fround","sign","cbrt","rnd","fix","hex","bit","lo32","hi32","rol","ror","bswap","popcount","clz","ctz","wrap8","wrap16","wrap32","sext8","sext16","sext32","bswap16","clamp","lerp","pin","fromCharCode"};
static Val MATHV, STRV;   /* STRV: the "String" object (v2.5: String.fromCharCode, like the simulator) */
static double elapsed_ms(void);
static ull rngs = 88172645463325252ULL;
static double rnd(void){ rngs ^= rngs << 13; rngs ^= rngs >> 7; rngs ^= rngs << 17; return (double)(rngs >> 11) / 9007199254740992.0; }
static double numarg(Val v){ if(v.t == T_NUM || v.t == T_BOOL) return v.u.n; lerr("Math: expected a number"); }
static int pin_level(int n);   /* defined after the global state S */
static Val callfn(int f, Val *a, int na){
  if(f == F_random) return Vn(rnd());
  if(f == F_fcc){   /* String.fromCharCode(c1, c2, ...): codes below 128 are one byte, larger ones are written as UTF-8 */
    Buf b = {0};
    for(int i = 0; i < na; i++){ ll c = toint(a[i]) & 0xFFFF;
      if(c < 128) bc(&b, (char)c); else if(c < 2048){ bc(&b, (char)(192 | (c >> 6))); bc(&b, (char)(128 | (c & 63))); }
      else { bc(&b, (char)(224 | (c >> 12))); bc(&b, (char)(128 | ((c >> 6) & 63))); bc(&b, (char)(128 | (c & 63))); } }
    char *t = btake(&b); Val r = Vsn(t ? t : "", b.n); free(t); return r; }
  if(f == F_pin){ if(na < 1) lerr("pin(n) needs a pin number"); return Vn(pin_level((int)numarg(a[0]))); }   /* v2.1: documented in ch. 6, missing in logl 2.0 */
  if(f >= F_hex && f <= F_bswap){   /* bit tools for low-level code */
    if(!na) lerr("Math: not enough arguments");
    double d0 = numarg(a[0]); ull v = (ull)(ll)dint(d0); uint32_t v32 = (uint32_t)v; int n = na > 1 ? (int)numarg(a[1]) : 0;
    if(f == F_hex){ int w = na > 1 ? n : 1; if(w < 1) w = 1; if(w > 16) w = 16; char t[40]; snprintf(t, sizeof t, "0x%0*llX", w, v); return Vs(t); }
    if(f == F_bit){ if(na < 2) lerr("Math: not enough arguments"); return Vn((double)((v >> (n & 63)) & 1)); }
    if(f == F_lo32) return Vn((double)v32);
    if(f == F_hi32) return Vn((double)(uint32_t)(v >> 32));
    if(f == F_rol){ if(na < 2) lerr("Math: not enough arguments"); n &= 31; return Vn((double)(uint32_t)((v32 << n) | (v32 >> ((32 - n) & 31)))); }
    if(f == F_ror){ if(na < 2) lerr("Math: not enough arguments"); n &= 31; return Vn((double)(uint32_t)((v32 >> n) | (v32 << ((32 - n) & 31)))); }
    return Vn((double)__builtin_bswap32(v32));
  }
  if(f >= F_popcount && f <= F_bswap16){   /* v2.0 extra bit tools */
    if(!na) lerr("Math: not enough arguments");
    ull v = (ull)(ll)dint(numarg(a[0])); uint32_t v32 = (uint32_t)v;
    switch(f){
    case F_popcount: return Vn((double)__builtin_popcountll(v));
    case F_clz: return Vn(v32 ? (double)__builtin_clz(v32) : 32.0);
    case F_ctz: return Vn(v32 ? (double)__builtin_ctz(v32) : 32.0);
    case F_wrap8: return Vn((double)(uint8_t)v); case F_wrap16: return Vn((double)(uint16_t)v); case F_wrap32: return Vn((double)v32);
    case F_sext8: return Vn((double)(int8_t)v); case F_sext16: return Vn((double)(int16_t)v); case F_sext32: return Vn((double)(int32_t)v32);
    default: return Vn((double)(uint16_t)(((v & 0xFF) << 8) | ((v >> 8) & 0xFF)));
    }
  }
  if(f == F_clamp){ if(na < 3) lerr("Math: clamp(x, lo, hi) needs 3 arguments"); double x_ = numarg(a[0]), lo_ = numarg(a[1]), hi_ = numarg(a[2]); return Vn(x_ < lo_ ? lo_ : x_ > hi_ ? hi_ : x_); }
  if(f == F_lerp){ if(na < 3) lerr("Math: lerp(a, b, t) needs 3 arguments"); double a_ = numarg(a[0]), b_ = numarg(a[1]), t_ = numarg(a[2]); return Vn(a_ + (b_ - a_) * t_); }
  if(f == F_fix){   /* fix(v,n): text with n decimals (default 2) */
    if(!na) lerr("Math: not enough arguments");
    int nd = na > 1 ? (int)numarg(a[1]) : 2; if(nd < 0) nd = 0; if(nd > 20) nd = 20;
    char tb[400]; snprintf(tb, sizeof tb, "%.*f", nd, numarg(a[0])); return Vs(tb);
  }
  if(f == F_rnd){   /* rnd(a,b): whole number from a to b, both included; rnd(n): 0..n; rnd(): 0..1 */
    if(!na) return Vn(rnd());
    double lo = 0, hi = numarg(a[0]); if(na > 1){ lo = hi; hi = numarg(a[1]); }
    if(hi < lo){ double tmp = lo; lo = hi; hi = tmp; }
    return Vn(floor(lo + rnd() * (hi - lo + 1)));
  }
  if(f == F_min || f == F_max){
    if(!na) lerr("Math: missing arguments");
    double r = numarg(a[0]);
    for(int i = 1; i < na; i++){ double q = numarg(a[i]); r = f == F_min ? (q < r ? q : r) : (q > r ? q : r); }
    return Vn(r);
  }
  int need = (f == F_pow || f == F_atan2 || f == F_hypot) ? 2 : 1;
  if(na < need) lerr("Math: not enough arguments");
  double x = numarg(a[0]), y = need > 1 ? numarg(a[1]) : 0;
  switch(f){
  case F_abs: return Vn(fabs(x)); case F_floor: return Vn(floor(x)); case F_ceil: return Vn(ceil(x));
  case F_round: return Vn(floor(x + 0.5)); case F_trunc: return Vn(trunc(x));
  case F_sqrt: return Vn(x >= 0 ? sqrt(x) : NAN); case F_pow: return Vn(pow(x, y));
  case F_sin: return Vn(sin(x)); case F_cos: return Vn(cos(x)); case F_tan: return Vn(tan(x));
  case F_asin: return Vn(asin(x)); case F_acos: return Vn(acos(x)); case F_atan: return Vn(atan(x)); case F_atan2: return Vn(atan2(x, y));
  case F_exp: return Vn(exp(x)); case F_log: return Vn(log(x)); case F_log2: return Vn(log2(x)); case F_log10: return Vn(log10(x));
  case F_hypot: return Vn(hypot(x, y)); case F_fround: return Vn((double)(float)x);
  case F_sign: return Vn((x > 0) - (x < 0)); default: return Vn(cbrt(x));
  }
}
static void math_init(void){
  MATHV = Vd(); dset(DP(MATHV), "PI", Vn(M_PI)); dset(DP(MATHV), "E", Vn(M_E));
  for(int i = 0; i < F_COUNT; i++) dset(DP(MATHV), FNN[i], Vf(i));
  STRV = Vd(); dset(DP(STRV), "fromCharCode", Vf(F_fcc));
}

/* ---------------------------------------------------------------- evaluacion */
static int isnumv(Val v){ return v.t == T_NUM || v.t == T_BOOL; }
static Val binop(int op, Val a, Val b){
  switch(op){
  case O_ADD:
    if(a.t == T_STR || b.t == T_STR){ Buf r = {0}; jbuf(&r, a); jbuf(&r, b); char *s = btake(&r); Val v = Vsn(s, r.n); free(s); return v; }
    if(isnumv(a) && isnumv(b)) return Vn(a.u.n + b.u.n);
    lerr("Invalid operands for +");
  case O_SUB: case O_MUL: case O_DIV: case O_MOD: case O_POW:
    if(!isnumv(a) || !isnumv(b)) lerr("Invalid operands for %s", OPN[op]);
    switch(op){ case O_SUB: return Vn(a.u.n - b.u.n); case O_MUL: return Vn(a.u.n * b.u.n);
      case O_DIV: return Vn(a.u.n / b.u.n); case O_MOD: return Vn(b.u.n == 0 ? NAN : fmod(a.u.n, b.u.n));
      default: return Vn(pow(a.u.n, b.u.n)); }
  case O_EQ: case O_SEQ: return Vb(veq(a, b));
  case O_NE: case O_SNE: return Vb(!veq(a, b));
  case O_LT: case O_GT: case O_LE: case O_GE: {
    int c;
    if(a.t == T_STR && b.t == T_STR){ int r = strcmp(CSTR(a), CSTR(b)); c = op == O_LT ? r < 0 : op == O_GT ? r > 0 : op == O_LE ? r <= 0 : r >= 0; }
    else if(isnumv(a) && isnumv(b)){ double x = a.u.n, y = b.u.n; c = op == O_LT ? x < y : op == O_GT ? x > y : op == O_LE ? x <= y : x >= y; }
    else lerr("Cannot compare these values");
    return Vb(c);
  }
  case O_BAND: return Vn((double)i32v(toint(a) & toint(b)));
  case O_BOR: return Vn((double)i32v(toint(a) | toint(b)));
  case O_XOR: return Vn((double)i32v(toint(a) ^ toint(b)));
  case O_SHL: return Vn((double)i32v((ll)((ull)toint(a) << (toint(b) & 31))));
  case O_SHR: return Vn((double)(i32v(toint(a)) >> (toint(b) & 31)));
  case O_USHR: return Vn((double)((toint(a) & 0xFFFFFFFFLL) >> (toint(b) & 31)));
  }
  lerr("Unsupported operator: %s", OPN[op]);
}
static void slice_idx(int len, Val *a, int na, int *s, int *e){
  ll st = na > 0 ? toint(a[0]) : 0, en = na > 1 ? toint(a[1]) : len;
  if(st < 0){ st += len; if(st < 0) st = 0; } if(st > len) st = len;
  if(en < 0){ en += len; if(en < 0) en = 0; } if(en > len) en = len;
  if(en < st) en = st; *s = (int)st; *e = (int)en;
}
static Val methods(Val o, const char *name, Val *a, int na){
  if(o.t == T_STR){
    char *s = CSTR(o); int len = SP(o)->len;
    if(!strcmp(name, "toUpperCase") || !strcmp(name, "toLowerCase")){
      Val r = Vsn(s, len); for(int i = 0; i < len; i++) CSTR(r)[i] = name[2] == 'U' ? toupper((unsigned char)s[i]) : tolower((unsigned char)s[i]); return r; }
    if(!strcmp(name, "trim")){ char *t = strip_n(s, len); Val r = Vs(t); free(t); return r; }
    if(!strcmp(name, "includes")){ if(!na || a[0].t != T_STR) lerr("includes needs a string"); return Vb(strstr(s, CSTR(a[0])) != NULL); }
    if(!strcmp(name, "indexOf")){ if(!na || a[0].t != T_STR) lerr("indexOf needs a string"); char *p = strstr(s, CSTR(a[0])); return Vn(p ? p - s : -1); }
    if(!strcmp(name, "charCodeAt")){ ll i = na ? toint(a[0]) : 0; if(i < 0 || i >= len) lerr("Index out of range"); return Vn((unsigned char)s[i]); }
    if(!strcmp(name, "slice")){ int st, en; slice_idx(len, a, na, &st, &en); return Vsn(s + st, en - st); }
    /* v2.5: more JavaScript-like text methods, so programs written in the simulator run unchanged: charAt, substring, substr, lastIndexOf, startsWith, endsWith,
     * repeat, padStart, padEnd, trimStart, trimEnd, replace, replaceAll, split (returns a list). */
    if(!strcmp(name, "charAt")){ ll i = na ? toint(a[0]) : 0; if(i < 0 || i >= len) return Vs(""); return Vsn(s + i, 1); }
    if(!strcmp(name, "substring")){ ll st = na > 0 ? toint(a[0]) : 0, en = na > 1 ? toint(a[1]) : len; if(st < 0) st = 0; if(en < 0) en = 0; if(st > len) st = len; if(en > len) en = len; if(st > en){ ll t2 = st; st = en; en = t2; } return Vsn(s + st, (int)(en - st)); }
    if(!strcmp(name, "substr")){ ll st = na > 0 ? toint(a[0]) : 0, n2 = na > 1 ? toint(a[1]) : len; if(st < 0){ st += len; if(st < 0) st = 0; } if(st > len) st = len; if(n2 < 0) n2 = 0; if(st + n2 > len) n2 = len - st; return Vsn(s + st, (int)n2); }
    if(!strcmp(name, "startsWith") || !strcmp(name, "endsWith")){
      if(!na) lerr("%s needs a text", name); char *p = jstr(a[0]); int pl = (int)strlen(p);
      int ok = pl <= len && (name[0] == 's' ? !memcmp(s, p, pl) : !memcmp(s + len - pl, p, pl)); free(p); return Vb(ok); }
    if(!strcmp(name, "lastIndexOf")){
      if(!na) lerr("lastIndexOf needs a text"); char *p = jstr(a[0]); int pl = (int)strlen(p), ix = -1;
      for(int i = len - pl; i >= 0; i--) if(!memcmp(s + i, p, pl)){ ix = i; break; } free(p); return Vn(ix); }
    if(!strcmp(name, "repeat")){
      ll k = na ? toint(a[0]) : 0; if(k < 0 || (len && k > 10000000 / len)) lerr("repeat: invalid count");
      Buf b = {0}; for(ll i = 0; i < k; i++) bcat(&b, s, len); char *t = btake(&b); Val r = Vsn(t ? t : "", b.n); free(t); return r; }
    if(!strcmp(name, "padStart") || !strcmp(name, "padEnd")){
      ll w = na ? toint(a[0]) : 0; char *pd = na > 1 ? jstr(a[1]) : xs(" "); int pl = (int)strlen(pd);
      if(w > 10000000) lerr("pad: width too large");
      if(w <= len || pl == 0){ free(pd); return Vsn(s, len); }
      int fill = (int)(w - len); Buf b = {0};
      if(name[3] == 'E') bcat(&b, s, len);
      for(int i = 0; i < fill; i++) bc(&b, pd[i % pl]);
      if(name[3] == 'S') bcat(&b, s, len);
      free(pd); char *t = btake(&b); Val r = Vsn(t, b.n); free(t); return r; }
    if(!strcmp(name, "trimStart") || !strcmp(name, "trimEnd")){
      int a0 = 0, e0 = len; if(name[4] == 'S') while(a0 < e0 && isspace((unsigned char)s[a0])) a0++; else while(e0 > a0 && isspace((unsigned char)s[e0 - 1])) e0--;
      return Vsn(s + a0, e0 - a0); }
    if(!strcmp(name, "replace") || !strcmp(name, "replaceAll")){
      if(na < 2) lerr("%s needs two texts", name); char *f = jstr(a[0]), *to = jstr(a[1]); int fl = (int)strlen(f), tl = (int)strlen(to), all = name[7] == 'A';
      Buf b = {0}; int i = 0, done = 0;
      while(i < len){
        if(fl > 0 && (all || !done) && i + fl <= len && !memcmp(s + i, f, fl)){ bcat(&b, to, tl); i += fl; done = 1; }
        else bc(&b, s[i++]);
      }
      free(f); free(to); char *t = btake(&b); Val r = Vsn(t ? t : "", b.n); free(t); return r; }
    if(!strcmp(name, "split")){
      Val r = Vl(); char *sep = na ? jstr(a[0]) : NULL; int sl = sep ? (int)strlen(sep) : 0;
      if(!sep){ lpush(LP(r), Vsn(s, len)); }
      else if(sl == 0){ for(int i = 0; i < len; i++) lpush(LP(r), Vsn(s + i, 1)); }
      else { int st = 0; for(int i = 0; i + sl <= len; ){ if(!memcmp(s + i, sep, sl)){ lpush(LP(r), Vsn(s + st, i - st)); i += sl; st = i; } else i++; } lpush(LP(r), Vsn(s + st, len - st)); }
      free(sep); return r; }
  } else if(o.t == T_LIST){
    List *l = LP(o);
    if(!strcmp(name, "includes") || !strcmp(name, "indexOf")){
      if(!na) lerr("%s needs an argument", name);
      int ix = -1; for(int i = 0; i < l->n; i++) if(veq(l->a[i], a[0])){ ix = i; break; }
      return name[0] == 'i' && name[1] == 'n' && name[2] == 'c' ? Vb(ix >= 0) : Vn(ix);
    }
    if(!strcmp(name, "slice")){ int st, en; slice_idx(l->n, a, na, &st, &en); Val r = Vl(); for(int i = st; i < en; i++) lpush(LP(r), vref(l->a[i])); return r; }
    if(!strcmp(name, "join")){
      char *sep = na ? jstr(a[0]) : xs(","); Buf b = {0};
      for(int i = 0; i < l->n; i++){ if(i) bs(&b, sep); jbuf(&b, l->a[i]); }
      free(sep); char *s = btake(&b); Val r = Vsn(s, b.n); free(s); return r;
    }
  }
  if(!strcmp(name, "toString")){
    /* v2.1: n.toString(radix) for whole numbers, like the simulator (JavaScript): 39.toString(16) = "27". Used by the official i2c_scan example. */
    if(o.t == T_NUM && na >= 1){
      int rx = (int)numarg(a[0]); double d = o.u.n;
      if(rx >= 2 && rx <= 36 && rx != 10 && d == floor(d) && fabs(d) < 9.2e18){
        long long v = (long long)d; int neg = v < 0; unsigned long long u = neg ? 0ULL - (unsigned long long)v : (unsigned long long)v;
        char tmp[80]; int n = 0; do { int dg = (int)(u % (unsigned)rx); tmp[n++] = (char)(dg < 10 ? '0' + dg : 'a' + dg - 10); u /= (unsigned)rx; } while(u);
        if(neg) tmp[n++] = '-';
        for(int i = 0; i < n / 2; i++){ char c = tmp[i]; tmp[i] = tmp[n - 1 - i]; tmp[n - 1 - i] = c; }
        return Vsn(tmp, n);
      }
    }
    char *s = jstr(o); Val r = Vs(s); free(s); return r;
  }
  lerr("Unknown method: %s", name);
}
static Val eval(Node *n, Scope *sc){
  switch(n->k){
  case 'n': return Vn(n->n);
  case 's': return Vs(n->s);
  case 'i': {
    Val *p = slookup(sc, n->s, NULL, NULL); if(p) return vref(*p);
    if(!strcmp(n->s, "true")) return Vb(1); if(!strcmp(n->s, "false")) return Vb(0);
    if(!strcmp(n->s, "null") || !strcmp(n->s, "undefined")) return Vu();
    if(!strcmp(n->s, "Infinity")) return Vn(INFINITY); if(!strcmp(n->s, "NaN")) return Vn(NAN);
    if(!strcmp(n->s, "Math")) return vref(MATHV);
    if(!strcmp(n->s, "String")) return vref(STRV);
    if(!strcmp(n->s, "t")) return Vn(elapsed_ms());
    Val *m = dget(DP(MATHV), n->s); if(m) return vref(*m);
    lerr("Undeclared variable: %s", n->s);
  }
  case 'A': { Val l = Vl(); for(int i = 0; i < n->na; i++) lpush(LP(l), eval(n->args[i], sc)); return l; }
  case '?': { Val c = eval(n->a, sc); int t = truthy(c); vdrop(c); return eval(t ? n->b : n->c, sc); }
  case 'u': {
    Val v = eval(n->a, sc), r;
    if(n->op == '!') r = Vb(!truthy(v));
    else if(n->op == '~') r = Vn((double)i32v(~toint(v)));
    else { if(!isnumv(v)){ vdrop(v); lerr("Invalid operand for %c", n->op); } r = Vn(n->op == '-' ? -v.u.n : v.u.n); }
    vdrop(v); return r;
  }
  case 'B': {
    int op = n->op;
    if(op == O_AND || op == O_OR || op == O_NC){
      Val a = eval(n->a, sc); int go = op == O_AND ? truthy(a) : op == O_OR ? !truthy(a) : a.t == T_UND;
      if(go){ vdrop(a); return eval(n->b, sc); } return a;
    }
    Val a = eval(n->a, sc), b = eval(n->b, sc);
    Val r; jmp_buf jb, *old = T->jb; T->jb = &jb;
    if(setjmp(jb)){ T->jb = old; vdrop(a); vdrop(b); longjmp(*old, 1); }
    r = binop(op, a, b); T->jb = old; vdrop(a); vdrop(b); return r;
  }
  case '.': {
    Val o = eval(n->a, sc), r = Vu();
    if(!strcmp(n->s, "length") && (o.t == T_LIST || o.t == T_STR)) r = Vn(o.t == T_LIST ? LP(o)->n : SP(o)->len);
    else if(o.t == T_DICT){ Val *p = dget(DP(o), n->s); if(p) r = vref(*p); }
    vdrop(o); return r;
  }
  case '[': {
    Val o = eval(n->a, sc), i = eval(n->b, sc), r = Vu();
    if(o.t == T_DICT){ char *k = jstr(i); Val *p = dget(DP(o), k); if(p) r = vref(*p); free(k); }
    else if(o.t == T_LIST || o.t == T_STR){
      ll ix = toint(i); int len = o.t == T_LIST ? LP(o)->n : SP(o)->len;
      if(ix >= 0 && ix < len) r = o.t == T_LIST ? vref(LP(o)->a[ix]) : Vsn(CSTR(o) + ix, 1);
    }
    vdrop(o); vdrop(i); return r;
  }
  case 'C': {
    Val av[n->na ? n->na : 1];
    for(int i = 0; i < n->na; i++) av[i] = Vu();
    jmp_buf jb, *old = T->jb; T->jb = &jb; int ne = 0; Val r = Vu();
    if(setjmp(jb)){ T->jb = old; for(int i = 0; i < n->na; i++) vdrop(av[i]); longjmp(*old, 1); }
    for(int i = 0; i < n->na; i++){ av[i] = eval(n->args[i], sc); ne++; }
    Node *f = n->a;
    if(f->k == '.'){
      Val o = eval(f->a, sc); Val *m = o.t == T_DICT ? dget(DP(o), f->s) : NULL;
      if(m && m->t == T_FN) r = callfn((int)m->u.n, av, n->na);
      else { Val *keep = NULL; (void)keep; r = methods(o, f->s, av, n->na); }
      vdrop(o);
    } else {
      Val fv = eval(f, sc); if(fv.t != T_FN){ vdrop(fv); lerr("Not a function"); }
      r = callfn((int)fv.u.n, av, n->na);
    }
    T->jb = old; for(int i = 0; i < n->na; i++) vdrop(av[i]); (void)ne; return r;
  }
  }
  lerr("Invalid expression");
}

/* ---------------------------------------------------------------- sentencias */
#define KWLIST X(use) X(print) X(var) X(set) X(repeat) X(for) X(if) X(wait) X(screen) X(display) X(reg) X(pin) X(on) X(loop) X(setup) X(expect) X(sound) X(serial) X(else) X(while) X(break) X(continue) X(input) X(ui) X(store) X(g3d) X(push) X(pop) X(remove) X(insert) X(sort) X(shuffle) X(split) X(each) X(def) X(call) X(return) X(elseif) X(console) X(mem) X(disk) X(exec) X(panic) X(stop) X(task) X(spawn) X(kill) X(join) X(import) X(try) X(lock) X(unlock) X(send) X(recv) X(yield) X(assert) X(sys) X(proc) X(surface) X(host) X(port) X(graphics3d) X(dyn2d) X(ram) X(cpu) X(irq) X(pci) X(dev) X(admin) X(catch) X(switch) X(case) X(default) X(i2c) X(spi) X(uart) X(watchdog) X(net) X(http) X(mqtt) X(os) X(lib)
enum {
#define X(n) K_##n,
KWLIST
#undef X
K_COUNT };
static const char *KWN[] = {
#define X(n) #n,
KWLIST
#undef X
};
static int kwid(const char *l){ for(int i = 0; i < K_COUNT; i++) if(!strcmp(KWN[i], l)) return i; return -1; }

struct Chunk;   /* v2.2: bytecode of a statement list, built the first time the list runs */
typedef struct { Stmt **v; int n, cap; struct Chunk *bc; } SL;
struct Stmt {
  int n, lg, kw, bad, has_alt, elif, has_body;
  const char *why;
  SV h, a, q; SV *o; char **ov; int no;     /* o[i]: segmentos de q[i]; ov[i]: valor unido tras la clave */
  char *els, *cv;
  SL body, alt, cat;
};
static void slp(SL *l, Stmt *s){ if(l->n == l->cap){ l->cap = l->cap ? l->cap * 2 : 8; l->v = xr(l->v, l->cap * sizeof(Stmt *)); } l->v[l->n++] = s; }

typedef struct { int n; char *m; } Diag;
typedef struct { Diag *v; int n, cap; } DV;
static void dpush(DV *d, int n, const char *m){ if(d->n == d->cap){ d->cap = d->cap ? d->cap * 2 : 8; d->v = xr(d->v, d->cap * sizeof(Diag)); } d->v[d->n].n = n; d->v[d->n].m = xs(m); d->n++; }
static void dpushf(DV *d, int n, const char *f, ...){ char t[512]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); dpush(d, n, t); }
static int dcmp(const void *a, const void *b){ const Diag *x = a, *y = b; return x->n != y->n ? x->n - y->n : strcmp(x->m, y->m); }

/* devuelve lista de grupos entre parentesis; 0 si esta mal formado */
static int grp(const char *s, SV *g){
  int d = 0, b = 0; size_t i = 0, len = strlen(s);
  while(i < len){
    char c = s[i];
    if(c == '"'){
      if(!d) return 0;
      const char *j = strchr(s + i + 1, '"'); if(!j) return 0; i = j - s;
    } else if(c == '('){ if(d == 0) b = (int)i + 1; d++; }
    else if(c == ')'){ d--; if(d < 0) return 0; if(d == 0) svp(g, xsn(s + b, i - b)); }
    else if(d == 0 && c != ' ') return 0;
    i++;
  }
  return d == 0;
}
static void sp_split(const char *s, SV *a){
  int d = 0, q = 0; size_t b = 0, len = strlen(s);
  for(size_t i = 0; i <= len; i++){
    int c = i < len ? s[i] : -1;
    if(c == '"') q = !q;
    if(!q && c != -1){ if(c == '(' || c == '[') d++; if(c == ')' || c == ']') d--; }
    if(i == len || (c == ',' && d == 0 && !q)){ svp(a, strip_n(s + b, i - b)); b = i + 1; }
  }
}
static Stmt *stm(const char *tin, int n, int lg){
  Stmt *x = calloc(1, sizeof *x); x->n = n; x->lg = lg; x->kw = -1;
  char *t = xs(tin); char *ei = strstr(t, " Else:");
  if(ei && ei > t){ x->els = xs(ei + 6); *ei = 0; }
  size_t hl = 0;
  if(isalpha((unsigned char)t[0]) || t[0] == '_'){ hl = 1; while(isalnum((unsigned char)t[hl]) || t[hl] == '_' || t[hl] == ':' || (unsigned char)t[hl] >= 0x80) hl++; }
  if(!hl){ x->bad = 1; x->why = "The line must start with a command name"; svp(&x->h, xs("?")); return x; }
  for(size_t i = 0, b = 0; i <= hl; i++) if(i == hl || t[i] == ':'){ svp(&x->h, xsn(t + b, i - b)); b = i + 1; }
  char *rest = strip_dup(t + hl); SV g = {0};
  if(!grp(rest, &g)){ x->bad = 1; x->why = "Unclosed parenthesis or quotes"; return x; }
  for(int i = 0; i < g.n; i++){
    char *s = g.v[i];
    if(strchr(s, '"')){
      for(char *p = s; (p = strchr(p, '"')); ){ char *e = strchr(p + 1, '"'); if(!e) break; svp(&x->q, xsn(p + 1, e - p - 1)); p = e + 1; }
    } else { x->a.n = 0; char *sc = strip_dup(s); if(*sc) sp_split(s, &x->a); free(sc); }
  }
  x->no = x->q.n; x->o = calloc(x->no ? x->no : 1, sizeof(SV)); x->ov = xm((x->no ? x->no : 1) * sizeof(char *));
  for(int i = 0; i < x->no; i++){
    const char *q = x->q.v[i]; size_t b = 0, L = strlen(q);
    for(size_t j = 0; j <= L; j++) if(j == L || q[j] == ';'){ svp(&x->o[i], strip_n(q + b, j - b)); b = j + 1; }
    Buf r = {0}; for(int j = 1; j < x->o[i].n; j++){ if(j > 1) bc(&r, ';'); bs(&r, x->o[i].v[j]); }
    x->ov[i] = btake(&r);
  }
  char *lo = lowerdup(x->h.v[0]); x->kw = kwid(lo); free(lo);
  return x;
}
/* opcion Key;valor -> valor (o NULL si no existe) */
static const char *og(Stmt *x, const char *k){
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], k)) return x->ov[i];
  return NULL;
}

typedef struct { int n; char *t; int o; } Line;
typedef struct { Line *L; int nL, pos, warned; const char *fl; DV *E, *W; } PC;
static int lgcode(const char *fl){ return !strcmp(fl, "log-") ? 0 : !strcmp(fl, "log+") ? 1 : !strcmp(fl, "log++") ? 2 : -1; }

static void blk(PC *c, int lg, int ol, SL *o){
  while(c->pos < c->nL){
    Line *x = &c->L[c->pos++];
    if(!strcmp(x->t, "}")){
      if(ol < 0){ dpush(c->E, x->n, "Closing brace } without a matching {"); continue; }
      return;
    }
    const char *t = x->t; int l = lg, tagged = 0;
    if(t[0] == '#'){
      int tg = -2; const char *r = NULL;
      if(t[1] == '+' && t[2] == '+'){ tg = 2; r = t + 3; } else if(t[1] == '+'){ tg = 1; r = t + 2; } else if(t[1] == '-'){ tg = 0; r = t + 2; }
      if(tg != -2){ l = tg; t = r; while(isspace((unsigned char)*t)) t++; tagged = 1; }
    }
    if(!tagged && l < 0){
      l = 1;
      if(!strcmp(c->fl, "logall") && !c->warned){ c->warned = 1; dpush(c->W, x->n, "Line without a #-, #+ or #++ tag: assuming #+"); }
    }
    Stmt *s = stm(t, x->n, l);
    if(x->o){ s->has_body = 1; blk(c, l, x->n, &s->body); }
    char *hn = lowerdup(s->h.v[0]);
    Stmt *q = o->n ? o->v[o->n - 1] : NULL;
    if(!strcmp(hn, "catch")){
      if(q && q->kw == K_try && !q->cv){
        q->cat = s->body; q->cv = s->h.n > 1 ? xs(s->h.v[1]) : xs("");
      } else dpush(c->E, x->n, "Catch without a Try right before it");
      free(hn); continue;
    }
    if(!strcmp(hn, "else") || !strcmp(hn, "elseif")){
      int isel = !strcmp(hn, "else");
      while(q && q->has_alt && q->alt.n == 1 && q->alt.v[0]->elif) q = q->alt.v[0];
      if(q && q->kw == K_if && !q->has_alt){
        if(isel){ q->alt = s->body; q->has_alt = 1; }
        else { s->h.v[0] = xs("If"); s->kw = K_if; s->elif = 1; slp(&q->alt, s); q->has_alt = 1; }
      } else dpush(c->E, x->n, isel ? "Else without an If right before it" : "ElseIf without an If right before it");
      free(hn); continue;
    }
    free(hn); slp(o, s);
  }
  if(ol >= 0) dpush(c->E, ol, "This brace { is never closed");
}

/* v2.1: "x += e" (also -= *= /=) -> Set:x("Value;x+(e)"). Only lines that used to be syntax errors match, so old programs are unaffected.
 * Returns a new string, or NULL if the line is not of that form (a line with a quote or ';' in the expression is left alone). */
static char *desugar_assign(const char *t){
  const char *p = t, *pre = "";
  if(p[0] == '#' && (p[1] == '+' || p[1] == '-')){ const char *q = p + 2; if(p[1] == '+' && *q == '+') q++; pre = p; p = q; while(*p == ' ' || *p == '\t') p++; }
  if(!(isalpha((unsigned char)*p) || *p == '_')) return NULL;
  const char *id = p; while(isalnum((unsigned char)*p) || *p == '_') p++;
  size_t idl = (size_t)(p - id);
  while(*p == ' ' || *p == '\t') p++;
  char op = *p; if(op != '+' && op != '-' && op != '*' && op != '/') return NULL;
  if(p[1] != '=' || p[2] == '=') return NULL;
  const char *e = p + 2; while(*e == ' ' || *e == '\t') e++;
  if(!*e || strchr(e, '"') || strchr(e, ';')) return NULL;
  size_t prel = (size_t)(id - pre); if(!*pre) prel = 0;
  Buf b = {0}; if(prel) bcat(&b, pre, (int)prel);
  bs(&b, "Set:"); bcat(&b, id, (int)idl); bs(&b, "(\"Value;"); bcat(&b, id, (int)idl); bc(&b, op); bc(&b, '('); bs(&b, e); bs(&b, ")\")");
  return btake(&b);
}

/* parse: devuelve 1 si hay cabecera valida (nodes relleno) */
static int parse(const char *src, const char *name, DV *E, DV *W, SL *nodes){
  PC c = {0}; c.E = E; c.W = W;
  /* Windows editors (Notepad, PowerShell) may add a BOM or save as UTF-16 */
  if((unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) src += 3;
  if(((unsigned char)src[0] == 0xFF && (unsigned char)src[1] == 0xFE) || ((unsigned char)src[0] == 0xFE && (unsigned char)src[1] == 0xFF) || (src[0] && !src[1])){
    dpush(E, 1, "File is saved as UTF-16: save it as UTF-8 (Notepad: Save As -> Encoding: UTF-8)"); return 0;
  }
  int n = 0; const char *p = src; Line *L = NULL; int cap = 0;
  /* ignora una primera linea tipo "#!/usr/bin/env logl" */
  if(src[0] == '#' && src[1] == '!'){ const char *e0 = strchr(src, '\n'); n = 1; p = e0 ? e0 + 1 : src + strlen(src); }
  for(;;){
    const char *e = strchr(p, '\n'); size_t len = e ? (size_t)(e - p) : strlen(p);
    n++;
    char *raw = xsn(p, len); char *cm = strstr(raw, "//"); if(cm) *cm = 0;
    char *t = strip_dup(raw); free(raw);
    { char *ds = desugar_assign(t); if(ds){ free(t); t = ds; } }
    if(!*t) free(t);
    else if(!strcmp(t, "{")){ if(c.nL) c.L[c.nL - 1].o = 1; free(t); }
    else {
      int o = 0, tl = (int)strlen(t);
      if(tl > 1 && t[tl - 1] == '{'){ t[tl - 1] = 0; char *u = strip_dup(t); free(t); t = u; o = 1; }
      if(c.nL == cap){ cap = cap ? cap * 2 : 64; c.L = xr(c.L, cap * sizeof(Line)); }
      c.L[c.nL].n = n; c.L[c.nL].t = t; c.L[c.nL].o = o; c.nL++;
    }
    if(!e) break; p = e + 1;
  }
  (void)L;
  if(!c.nL){ dpush(E, 1, "Missing language header, for example <log+>"); return 0; }
  Line h = c.L[0]; c.pos = 1;
  char *ht = lowerdup(h.t); int ok = 0; char *fl = NULL;
  if(ht[0] == '<'){
    size_t l = strlen(ht);
    if(ht[l - 1] == '>'){ char *in = strip_n(ht + 1, l - 2);
      if(!strcmp(in, "log++") || !strcmp(in, "log+-") || !strcmp(in, "log+") || !strcmp(in, "log-") || !strcmp(in, "logall")){ ok = 1; fl = in; } else free(in); }
  }
  free(ht);
  if(!ok){ dpush(E, h.n, "Missing language header, for example <log+>"); return 0; }
  c.fl = fl;
  const char *dot = strrchr(name, '.'); char *ext = lowerdup(dot ? dot + 1 : name);
  if(strcmp(ext, fl)) dpushf(W, h.n, "Header <%s> does not match the file extension .%s", fl, ext);
  free(ext);
  blk(&c, lgcode(fl), -1, nodes);
  return 1;
}

static int hasop(Stmt *x, const char **list);
static int has_show(SL *ns){ for(int i = 0; i < ns->n; i++){ Stmt *x = ns->v[i]; if((x->kw == K_screen || x->kw == K_display || x->kw == K_reg) && hasop(x, (const char *[]){"show", NULL})) return 1; if(has_show(&x->body) || has_show(&x->alt) || has_show(&x->cat)) return 1; } return 0; }
static int has_wait(SL *ns){ for(int i = 0; i < ns->n; i++) if(ns->v[i]->kw == K_wait || has_wait(&ns->v[i]->body)) return 1; return 0; }

static double lcs_ratio(const char *a, int la, const char *b, int lb){
  /* Ratcliff/Obershelp como difflib */
  if(!la || !lb) return 0;
  int best = 0, ia = 0, ib = 0;
  for(int i = 0; i < la; i++) for(int j = 0; j < lb; j++){ int k = 0; while(i + k < la && j + k < lb && a[i+k] == b[j+k]) k++; if(k > best){ best = k; ia = i; ib = j; } }
  if(!best) return 0;
  return best + lcs_ratio(a, ia, b, ib) + lcs_ratio(a + ia + best, la - ia - best, b + ib + best, lb - ib - best);
}
static const char *HWOPS[] = {"map", "unmap", "read", "write", "set", "clear", "toggle", NULL};
static const char *SCROPS[] = {"resolution", "clear", "pixel", "rect", "circle", "line", "text", "get", "show", "blit", NULL};
typedef struct { int res, ids_done; SV ids; } ChkSt;
static int hasop(Stmt *x, const char **list){
  for(int i = 0; i < x->h.n; i++) for(int j = 0; list[j]; j++) if(!strcasecmp(x->h.v[i], list[j])) return j + 1;
  return 0;
}
static void collect_ids(SL *ns, SV *ids){
  for(int i = 0; i < ns->n; i++){
    Stmt *x = ns->v[i];
    if(x->kw == K_ui && !x->bad){ const char *id = og(x, "id"); if(id && *id) svp(ids, xs(id)); }
    collect_ids(&x->body, ids); collect_ids(&x->alt, ids); collect_ids(&x->cat, ids);
  }
}
static void chk_opts(Stmt *x, DV *W, const char *name, const char **valid){
  for(int i = 0; i < x->no; i++){
    const char *a = x->o[i].v[0]; int ok = 0; for(int j = 0; valid[j]; j++) if(!strcasecmp(a, valid[j])) ok = 1;
    if(!ok){ Buf b = {0}; for(int j = 0; valid[j]; j++){ if(j) bs(&b, ", "); bs(&b, valid[j]); } dpushf(W, x->n, "Unknown command \"%s\" in %s\n  -> Valid: %s", a, name, btake(&b)); }
  }
}
static void chk(SL *ns, DV *E, DV *W, ChkSt *s){
  if(!s->ids_done){ s->ids_done = 1; collect_ids(ns, &s->ids); }
  for(int i = 0; i < ns->n; i++){
    Stmt *x = ns->v[i]; int k = x->kw, l = x->lg, n = x->n;
    if(x->bad){ dpushf(E, n, "Syntax error: %s", x->why); continue; }
    if(k < 0){
      char *lo = lowerdup(x->h.v[0]); int bi = -1; double br = 0.6;
      for(int j = 0; j < K_COUNT; j++){ double r = 2.0 * lcs_ratio(lo, (int)strlen(lo), KWN[j], (int)strlen(KWN[j])) / (strlen(lo) + strlen(KWN[j])); if(r >= br){ br = r; bi = j; } }
      if(bi >= 0) dpushf(E, n, "Unknown command: %s (did you mean %s?)", x->h.v[0], KWN[bi]);
      else dpushf(E, n, "Unknown command: %s", x->h.v[0]);
      free(lo); continue;
    }
    if(k == K_reg && l != 0) dpush(E, n, "Reg: is exclusive to Log-");
    if(k == K_port && l != 0) dpush(E, n, "Port: is exclusive to Log-");
    if((k == K_ram || k == K_cpu || k == K_irq || k == K_pci || k == K_dev || k == K_admin) && l != 0) dpushf(E, n, "%s: is exclusive to Log-", x->h.v[0]);
    if(k == K_screen || k == K_display || k == K_reg){
      if(k == K_reg && hasop(x, HWOPS)){ /* acceso a registros reales: sin chequeos de pantalla */ }
      else {
        int p = hasop(x, SCROPS);
        if(!p) dpush(E, n, "Unknown screen operation");
        else if(l == 2) dpush(E, n, "Log++ has no screen: use Log+ or Log-");
        else if(p == 1) s->res = 1;
        else if(l == 0 && !s->res) dpush(E, n, "Log- requires Resolution before drawing");
      }
    }
    if(k == K_var){
      const char *t = x->h.n > 2 ? x->h.v[1] : NULL;
      if(l == 0 && !t) dpush(E, n, "Log- requires a type: Var:U8:name(\"Value;0\")");
      if(t && typidx(t) < 0) dpushf(E, n, "Unknown type: %s", x->h.v[1]);
      if(t && l == 1) dpushf(W, n, "Log+ infers the type: you can remove %s", x->h.v[1]);
    }
    if(k == K_g3d || k == K_graphics3d){
      static const char *G3OPS[] = {"cube", "sphere", "torus", "pyramid", "cylinder", "cone", "plane", "diamond", "object", "set", "remove", "info", "list", "meshes", "load", "save", "pick", "project", "render", "clear", "scene", "camera", "orbit", "light", NULL};
      static const char *G3OPT[] = {"id", "x", "y", "z", "size", "color", "rx", "ry", "rz", "s", "sx", "sy", "sz", "visible", "mesh", "name", "file", "fit", "twosided", "into", "tx", "ty", "tz", "fov", "mode", "bg", "ambient", "grid", "yaw", "pitch", "dist", "dyaw", "dpitch", "zoom", NULL};
      const char *op = x->h.n > 1 ? x->h.v[1] : ""; int okop = 0; for(int j = 0; G3OPS[j]; j++) if(!strcasecmp(op, G3OPS[j])) okop = 1;
      if(l == 2) dpush(E, n, "Log++ has no screen: G3D cannot be used here\n  -> Use Log+ or Log-");
      else if(l == 0 && !s->res) dpush(E, n, "Log- requires Resolution before using G3D\n  -> Add Screen:Resolution(...) above");
      if(!okop) dpushf(E, n, "Unknown G3D operation: %s\n  -> Valid: cube, sphere, torus, pyramid, cylinder, cone, plane, diamond, object, set, remove, info, list, meshes, load, save, pick, project, render, clear, scene, camera, orbit, light", op);
      chk_opts(x, W, x->h.v[0], G3OPT);
    }
    if(k == K_ui){
      static const char *UIOPT[] = {"id", "label", "text", "min", "max", "value", "options", "rows", "cols", "syntax", "goto", "what", "into", NULL};
      if(l != 1) dpush(E, n, "UIVisuals only works in Log+ and in #+ lines of mixed files\n  -> Change the header to <log+> or tag the line with #+");
      chk_opts(x, W, "UI", UIOPT);
    }
    if(k == K_dyn2d && l == 2) dpush(E, n, "Log++ has no screen: Dyn2D cannot be used here\n  -> Use Log+ or Log-");
    if(k == K_on){
      const char *m = x->h.n > 1 ? x->h.v[1] : ""; int ok = !strcasecmp(m, "start_button") || !strcasecmp(m, "key") || !strcasecmp(m, "canvas") || !strcasecmp(m, "timer") || !strcasecmp(m, "mouse") || !strcasecmp(m, "pin") || !strcasecmp(m, "net");
      if(!strcasecmp(m, "net")){
        const char *e0 = x->no ? x->o[0].v[0] : "";
        if(strcasecmp(e0, "request") && strcasecmp(e0, "connection") && strcasecmp(e0, "data") && strcasecmp(e0, "udp") && strcasecmp(e0, "closed") && strcasecmp(e0, "wsopen") && strcasecmp(e0, "wsmessage") && strcasecmp(e0, "wsclose") && strcasecmp(e0, "message")) dpushf(E, n, "On:Net: use Request, Connection, Data, Udp, Closed, WsOpen, WsMessage, WsClose or Message (not %s)", e0);
      }
      if(!strcasecmp(m, "pin")){   /* v2.1: On:Pin(N)("Rising"|"Falling"|"Change") */
        if(x->a.n < 1) dpush(E, n, "On:Pin needs a pin number: On:Pin(5)(\"Rising\")");
        else if(x->no){ const char *e0 = x->o[0].v[0]; if(strcasecmp(e0, "rising") && strcasecmp(e0, "falling") && strcasecmp(e0, "change")) dpushf(E, n, "On:Pin: use Rising, Falling or Change (not %s)", e0); }
      }
      for(int j = 0; j < s->ids.n && !ok; j++) if(!strcasecmp(s->ids.v[j], m)) ok = 1;
      if(!ok) dpushf(W, n, "On:%s: that event does not exist, nor a widget with that Id\n  -> Events: START_BUTTON or the Id of a UI widget", m);
    }
    if(k == K_case || k == K_default){ dpushf(E, n, "%s is only valid directly inside a Switch", x->h.v[0]); continue; }
    if(k == K_switch){
      if(x->a.n < 1) dpush(E, n, "Switch needs an expression: Switch(expr)");
      if(!x->has_body) dpush(E, n, "Switch needs a block { ... } with Case(...) and Default");
      int nd = 0;
      for(int j = 0; j < x->body.n; j++){
        Stmt *c = x->body.v[j];
        if(c->bad){ dpushf(E, c->n, "Syntax error: %s", c->why); continue; }
        if(c->kw == K_case){ if(c->a.n < 1) dpush(E, c->n, "Case needs at least one value: Case(1) or Case(1,2)"); }
        else if(c->kw == K_default){ if(++nd > 1) dpush(E, c->n, "Switch has more than one Default"); }
        else { dpush(E, c->n, "Only Case(...) and Default are allowed directly inside a Switch"); continue; }
        chk(&c->body, E, W, s);
      }
      continue;
    }
    if(k == K_i2c || k == K_spi || k == K_uart || k == K_net || k == K_http || k == K_mqtt){   /* v2.1: unknown operation = compile error, like the simulator */
      const char *op = x->h.n > 1 ? x->h.v[1] : "", *okl = k == K_i2c ? "write read scan close" : k == K_spi ? "open transfer write read close" : k == K_net ? "tcp udp http respond ws" : k == K_http ? "get post" : k == K_mqtt ? "connect subscribe unsubscribe publish close" : "open write read close";
      int found = 0; size_t ol = strlen(op); const char *q = okl;
      while(*q){ const char *e = strchr(q, ' '); size_t l2 = e ? (size_t)(e - q) : strlen(q); if(l2 == ol && !strncasecmp(q, op, l2)) found = 1; q += l2; if(*q == ' ') q++; }
      if(!found) dpushf(E, n, "Unknown %s operation: %s (valid: %s)", x->h.v[0], op, okl);
    }
    if(k == K_expect && l != 0) dpush(E, n, "Expect is exclusive to Log-");
    if(k == K_loop && (x->h.n == 1 || !strcasecmp(x->h.v[1], "forever")) && !has_wait(&x->body))
      dpush(W, n, "Loop without Wait: the CPU will sit at 100%");
    chk(&x->body, E, W, s); chk(&x->alt, E, W, s); chk(&x->cat, E, W, s);
  }
}

/* ---------------------------------------------------------------- framebuffer */
typedef struct { unsigned char r, g, b; } Col;
typedef struct { int w, h; unsigned char *d; } FB;
static const struct { char c; const char *g; } FONT3[] = {
 {'A',".#. #.# ### #.# #.#"},{'B',"##. #.# ##. #.# ##."},{'C',".## #.. #.. #.. .##"},{'D',"##. #.# #.# #.# ##."},
 {'E',"### #.. ##. #.. ###"},{'F',"### #.. ##. #.. #.."},{'G',".## #.. #.# #.# .##"},{'H',"#.# #.# ### #.# #.#"},
 {'I',"### .#. .#. .#. ###"},{'J',"..# ..# ..# #.# .#."},{'K',"#.# #.# ##. #.# #.#"},{'L',"#.. #.. #.. #.. ###"},
 {'M',"#.# ### ### #.# #.#"},{'N',"##. #.# #.# #.# #.#"},{'O',".#. #.# #.# #.# .#."},{'P',"##. #.# ##. #.. #.."},
 {'Q',".#. #.# #.# ##. .##"},{'R',"##. #.# ##. #.# #.#"},{'S',".## #.. .#. ..# ##."},{'T',"### .#. .#. .#. .#."},
 {'U',"#.# #.# #.# #.# ###"},{'V',"#.# #.# #.# #.# .#."},{'W',"#.# #.# ### ### #.#"},{'X',"#.# #.# .#. #.# #.#"},
 {'Y',"#.# #.# .#. .#. .#."},{'Z',"### ..# .#. #.. ###"},
 {'0',"### #.# #.# #.# ###"},{'1',".#. ##. .#. .#. ###"},{'2',"##. ..# .#. #.. ###"},{'3',"##. ..# .#. ..# ##."},
 {'4',"#.# #.# ### ..# ..#"},{'5',"### #.. ##. ..# ##."},{'6',".## #.. ### #.# ###"},{'7',"### ..# .#. .#. .#."},
 {'8',"### #.# ### #.# ###"},{'9',"### #.# ### ..# ##."},
 {'.',"... ... ... ... .#."},{',',"... ... ... .#. #.."},{':',"... .#. ... .#. ..."},{';',"... .#. ... .#. #.."},
 {'!',".#. .#. .#. ... .#."},{'?',"##. ..# .#. ... .#."},{'-',"... ... ### ... ..."},{'+',"... .#. ### .#. ..."},
 {'=',"... ### ... ### ..."},{'*',"#.# .#. ### .#. #.#"},{'/',"..# ..# .#. #.. #.."},{'(',".## #.. #.. #.. .##"},
 {')',"##. ..# ..# ..# ##."},{'<',"..# .#. #.. .#. ..#"},{'>',"#.. .#. ..# .#. #.."},{'_',"... ... ... ... ###"},
 {'\'',".#. .#. ... ... ..."},{'"',"#.# #.# ... ... ..."},{'%',"#.# ..# .#. #.. #.#"},{'#',"#.# ### #.# ### #.#"},
 {'[',"##. #.. #.. #.. ##."},{']',".## ..# ..# ..# .##"},{' ',"... ... ... ... ..."},{0,NULL}};

static FB *fb_new(double w, double h){
  FB *f = xm(sizeof *f); ll W = dint(w), H = dint(h);
  f->w = W < 1 ? 1 : W > 1920 ? 1920 : (int)W; f->h = H < 1 ? 1 : H > 1080 ? 1080 : (int)H;
  f->d = calloc((size_t)f->w * f->h * 3, 1); return f;
}
static void fb_put(FB *f, ll x, ll y, Col c){ if(x >= 0 && x < f->w && y >= 0 && y < f->h){ unsigned char *p = f->d + ((size_t)y * f->w + x) * 3; p[0] = c.r; p[1] = c.g; p[2] = c.b; } }
static Col fb_get(FB *f, ll x, ll y){ Col c = {0, 0, 0}; if(x >= 0 && x < f->w && y >= 0 && y < f->h){ unsigned char *p = f->d + ((size_t)y * f->w + x) * 3; c.r = p[0]; c.g = p[1]; c.b = p[2]; } return c; }
static void fb_rect(FB *f, ll x, ll y, ll w, ll h, Col c){
  for(ll yy = y < 0 ? 0 : y; yy < y + h && yy < f->h; yy++) for(ll xx = x < 0 ? 0 : x; xx < x + w && xx < f->w; xx++) fb_put(f, xx, yy, c);
}
static void fb_line(FB *f, ll x0, ll y0, ll x1, ll y1, Col c){
  ll dx = llabs(x1 - x0), dy = -llabs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
  for(;;){
    fb_put(f, x0, y0, c); if(x0 == x1 && y0 == y1) break;
    ll e2 = 2 * e; if(e2 >= dy){ e += dy; x0 += sx; } if(e2 <= dx){ e += dx; y0 += sy; }
  }
}
static void fb_circle(FB *f, ll cx, ll cy, ll r, Col c, int fill){
  for(ll dy = -r; dy <= r; dy++) for(ll dx = -r; dx <= r; dx++){
    ll d = dx * dx + dy * dy;
    if(fill ? d <= r * r : (r * r - r <= d && d <= r * r + r)) fb_put(f, cx + dx, cy + dy, c);
  }
}
static void fb_text(FB *f, ll x, ll y, const char *t, Col c, ll sc){
  ll x0 = x; if(sc < 1) sc = 1;
  for(const unsigned char *p = (const unsigned char *)t; *p; p++){
    if((*p & 0xC0) == 0x80) continue;
    if(*p == '\n'){ x = x0; y += 6 * sc; continue; }
    int ch = toupper(*p);
    for(int i = 0; FONT3[i].g; i++) if(FONT3[i].c == ch){
      const char *g = FONT3[i].g;
      for(int r = 0; r < 5; r++) for(int q = 0; q < 3; q++) if(g[r * 4 + q] == '#') fb_rect(f, x + q * sc, y + r * sc, sc, sc, c);
      break;
    }
    x += 4 * sc;
  }
}
static void fb_blit(FB *d, FB *src, ll x, ll y, ll w, ll h){
  if(w < 0) w = src->w; if(h < 0) h = src->h;
  unsigned char *sd = xm((size_t)src->w * src->h * 3); memcpy(sd, src->d, (size_t)src->w * src->h * 3);
  for(ll yy = 0; yy < h; yy++) for(ll xx = 0; xx < w; xx++){
    size_t i = (((size_t)(yy * src->h / (h ? h : 1))) * src->w + (size_t)(xx * src->w / (w ? w : 1))) * 3;
    Col c = {sd[i], sd[i+1], sd[i+2]}; fb_put(d, x + xx, y + yy, c);
  }
  free(sd);
}
static int term_cols(void){
#ifdef _WIN32
  CONSOLE_SCREEN_BUFFER_INFO ci;
  if(GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &ci)) return ci.srWindow.Right - ci.srWindow.Left + 1;
  return 80;
#else
  struct winsize ws; if(ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return ws.ws_col; return 80;
#endif
}
static char *fb_render(FB *f, int ansi){
  int cols = term_cols() - 1; if(cols > f->w) cols = f->w; if(cols < 1) cols = 1;
  int step = (f->w + cols - 1) / cols; if(step < 1) step = 1;
  Buf b = {0};
  for(int y = 0; y < f->h; y += step * 2){
    for(int x = 0; x < f->w; x += step){
      Col t = fb_get(f, x, y), u = {0, 0, 0}; if(y + step < f->h) u = fb_get(f, x, y + step);
      if(ansi){ char s[96]; snprintf(s, sizeof s, "\x1b[38;2;%d;%d;%dm\x1b[48;2;%d;%d;%dm\xe2\x96\x80", t.r, t.g, t.b, u.r, u.g, u.b); bs(&b, s); }
      else { int v = (int)((t.r + t.g + t.b + u.r + u.g + u.b) / 6.0 * 9 / 255); bc(&b, " .:-=+*#%@"[v > 9 ? 9 : v]); }
    }
    if(ansi) bs(&b, "\x1b[0m");
    if(y + step * 2 < f->h) bc(&b, '\n');
  }
  return btake(&b);
}
/* PNG con bloques deflate "stored" (sin zlib) */
static uint32_t crc_t[256]; static int crc_ok;
static uint32_t crc32u(uint32_t c, const unsigned char *p, size_t n){
  if(!crc_ok){ for(uint32_t i = 0; i < 256; i++){ uint32_t k = i; for(int j = 0; j < 8; j++) k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1; crc_t[i] = k; } crc_ok = 1; }
  c = ~c; for(size_t i = 0; i < n; i++) c = crc_t[(c ^ p[i]) & 255] ^ (c >> 8); return ~c;
}
static void be32(unsigned char *p, uint32_t v){ p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void pchunk(FILE *f, const char *t, const unsigned char *d, uint32_t n){
  unsigned char h[8]; be32(h, n); memcpy(h + 4, t, 4); fwrite(h, 1, 8, f); if(n) fwrite(d, 1, n, f);
  uint32_t c = crc32u(0, (const unsigned char *)t, 4); c = crc32u(c, d, n); unsigned char e[4]; be32(e, c); fwrite(e, 1, 4, f);
}
static int fb_png(FB *f, const char *path){
  size_t rawn = (size_t)f->h * (f->w * 3 + 1); unsigned char *raw = xm(rawn);
  for(int y = 0; y < f->h; y++){ raw[(size_t)y * (f->w * 3 + 1)] = 0; memcpy(raw + (size_t)y * (f->w * 3 + 1) + 1, f->d + (size_t)y * f->w * 3, f->w * 3); }
  size_t nb = (rawn + 65534) / 65535, zn = 2 + rawn + nb * 5 + 4; unsigned char *z = xm(zn), *q = z;
  *q++ = 0x78; *q++ = 1; uint32_t a = 1, b = 0;
  for(size_t i = 0; i < rawn; i++){ a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
  for(size_t off = 0; off < rawn; ){ size_t n = rawn - off > 65535 ? 65535 : rawn - off; *q++ = off + n >= rawn; *q++ = n & 255; *q++ = n >> 8; *q++ = ~n & 255; *q++ = (~n >> 8) & 255; memcpy(q, raw + off, n); q += n; off += n; }
  be32(q, (b << 16) | a); q += 4;
  FILE *fp = fopen(path, "wb"); if(!fp){ free(raw); free(z); return -1; }
  fwrite("\x89PNG\r\n\x1a\n", 1, 8, fp);
  unsigned char ih[13]; be32(ih, f->w); be32(ih + 4, f->h); ih[8] = 8; ih[9] = 2; ih[10] = ih[11] = ih[12] = 0;
  pchunk(fp, "IHDR", ih, 13); pchunk(fp, "IDAT", z, (uint32_t)(q - z)); pchunk(fp, "IEND", NULL, 0);
  fclose(fp); free(raw); free(z); return 0;
}

/* ---------------------------------------------------------------- estado global */
enum { ST_OK, ST_BRK, ST_CNT, ST_RET, ST_STOP };
struct Task { char *name; volatile int on, stop; int proc, every; SL *body; Scope *sc; };
typedef struct { char *file; Scope *sc; } Mod;
typedef struct { unsigned char *base; size_t len, maplen; char *id; int fd; void *map; } RMap;
enum { EV_KEY, EV_MOUSE, EV_CANVAS, EV_START, EV_UI, EV_PIN, EV_NET };
typedef struct { int kind; char sub[16]; char id[64]; SL *body; Scope *sc; } EvH;
typedef struct { int kind; char sub[16]; char id[64]; char key[64]; char val[256]; double mx, my; int btn, isnum; char *big; int blen; } Ev;   /* big: malloc'd payload (network data), freed after the handlers ran */
static struct {
  char *root_dir, *png, *path; char *argv0; int nowin, nobrowser, kiosk, forcewin, winmode, nwforce, port, nstdin; int nowait, show_end, autowin, ansi, hw, showfirst, tid, pid;
  volatile int stop; volatile sig_atomic_t gotint;
  FB *fb; Scope *root; unsigned char *MEM; size_t memsz; int allowraw, allow_disk, allow_pins, allow_net, allow_os, allow_ffi, fakegpio, npinh, evthread; int pins[64];
  Val vd; char *vdpath, *stpath; double t0;
  struct { char *id; FB *fb; } surf[64]; int nsurf;
  Val queues, locks;
  Task **tasks; int ntasks, ctasks;
  EvH evh[64]; int nevh, keythread;
  struct { int on, closed, seen, native, port, fw, fh; double last, bye, lastp; char token[40]; unsigned char *fd; unsigned fver, uver; char snd[256]; } win;
  int hasfg, hasbg; Col fg, bg;
  Mod mods[64]; int nmods; struct { char *alias; Mod *m; } al[64]; int nal;
  RMap rm[16]; int nrm; volatile uint32_t *gpio; int ioperm_done;
  ChkSt chkst;
} S;

static void out(const char *m){ fputs(m, stdout); fputc('\n', stdout); fflush(stdout); }
static void outn(const char *m){ fputs(m, stdout); fflush(stdout); }
static double now(void){
#ifdef _WIN32
  LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
  return (double)c.QuadPart / (double)f.QuadPart;
#else
  struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9;
#endif
}
static double elapsed_ms(void);
static void irq_poll(void);
static void present(void);
static void present_maybe(void);
static int win_ensure(void);
static int nw_start(void);
static const char *nw_name(void);
static void win_sound(double f, double ms);
static const char *esc(const char *c){ return S.ansi ? c : ""; }
/* v2.1: gil_want counts threads waiting for the GIL, so a busy loop hands the lock over when an event is waiting (low latency) */
static volatile int gil_want;
static void gil_lock(void){ __sync_fetch_and_add(&gil_want, 1); pthread_mutex_lock(&GIL); __sync_fetch_and_sub(&gil_want, 1); }
static void gil_yield(void){ pthread_mutex_unlock(&GIL); if(gil_want){ for(int i = 0; i < 400 && gil_want; i++) sched_yield(); } else sched_yield(); pthread_mutex_lock(&GIL); }
static void nap(int us){ pthread_mutex_unlock(&GIL); usleep(us); gil_lock(); }
static int chk_stop(void){ return S.stop || (T->task && T->task->stop); }
static double elapsed_ms(void){ return floor((now() - S.t0) * 1000); }
static int sleep_ms(double ms, int force){
  if(S.win.on){ if(ms > 2) present(); else present_maybe(); }
  if(S.nowait && !force) return chk_stop();
  double end = now() + ms / 1000;
  for(;;){
    if(chk_stop()) return 1;
    irq_poll();
    double r = end - now(); if(r <= 0) return 0;
    nap(r > 0.005 ? 5000 : (int)(r * 1e6) + 1);
  }
}
static char *readline_nogil(void){
  pthread_mutex_unlock(&GIL);
  char *line = NULL; size_t cap = 0; ssize_t n = getline(&line, &cap, stdin);
  pthread_mutex_lock(&GIL);
  if(n < 0){ free(line); return NULL; }
  while(n > 0 && (line[n-1] == '\n' || line[n-1] == '\r')) line[--n] = 0;
  return line;
}

static Val ev(const char *e){ return eval(compile(e), T->cur); }
static double evd(const char *e){ Val v = ev(e); double d = tonum(v); vdrop(v); return d; }
static ll evi(const char *e){ return dint(evd(e)); }
static char *fm(const char *t){
  Buf b = {0};
  for(const char *p = t; *p; ){
    if(*p == '{'){
      const char *e = strchr(p + 1, '}');
      if(e && e > p + 1){ char *in = xsn(p + 1, e - p - 1); Val v = ev(in); char *s = jstr(v); bs(&b, s); free(s); vdrop(v); free(in); p = e + 1; continue; }
    }
    bc(&b, *p++);
  }
  return btake(&b);
}
static const char *arg(Stmt *x, int i){ if(i >= x->a.n) lerr("Missing argument %d of %s", i + 1, x->h.v[0]); return x->a.v[i]; }
static const char *hw_(Stmt *x, int i){ return i < x->h.n ? x->h.v[i] : ""; }
static Val valof(Stmt *x){
  const char *t = og(x, "text");
  if(t){ char *s = fm(t); Val v = Vs(s); free(s); return v; }
  t = og(x, "value"); if(t) return ev(t);
  return x->a.n ? ev(x->a.v[0]) : Vu();
}
static void into(Stmt *x, Val v){
  const char *to = og(x, "into");
  if(!to){ vdrop(v); return; }
  if(!shas(T->cur, to)){ vdrop(v); lerr("Undeclared variable: %s", to); }
  ssetv(T->cur, to, v);
}
static void into_need(Stmt *x){ if(!og(x, "into")) lerr("Undeclared variable: (missing Into)"); }
static char *jstrdup_nl(Val v){ /* jstr y \\n -> salto de linea */
  char *s = jstr(v); Buf b = {0};
  for(char *p = s; *p; p++){ if(p[0] == '\\' && p[1] == 'n'){ bc(&b, '\n'); p++; } else bc(&b, *p); }
  free(s); return btake(&b);
}
static void mc(ll a){ if(a < 0 || a >= (ll)S.memsz) lerr("Address out of range: %lld", a); }

static int ex(SL *ns, Scope *sc);
static int one(Stmt *x, Scope *sc);

static SL *load(const char *f, const char *fr){
  char *text = NULL;
  if(!strcmp(fr, "disk")){ Val *p = dget(DP(S.vd), f); if(p && p->t == T_STR) text = xs(CSTR(*p)); }
  else { char *pp = pjoin(S.root_dir, f); struct stat st; if(!stat(pp, &st) && S_ISREG(st.st_mode)) text = readfile(pp, NULL); free(pp); }
  if(!text) lerr("file not found: %s (in %s)", f, fr);
  DV E = {0}, W = {0}; SL *nodes = calloc(1, sizeof(SL)); ChkSt cs = {0};
  if(parse(text, f, &E, &W, nodes)) chk(nodes, &E, &W, &cs);
  free(text);
  if(E.n) lerr("%s l.%d: %s", f, E.v[0].n, E.v[0].m);
  return nodes;
}
static void reg_defs(SL *nodes, Scope *top, Scope *root){
  for(int i = 0; i < nodes->n; i++) if(nodes->v[i]->kw == K_def && nodes->v[i]->h.n > 1) fn_set(top, nodes->v[i]->h.v[1], nodes->v[i], root);
}
static void vdsave(void){
  Buf b = {0}; jdump(&b, S.vd); char *s = btake(&b); writefile(S.vdpath, s, b.n, "wb"); free(s);
}

/* ---------------------------------------------------------------- tareas */
static Task *task_find(const char *n){ for(int i = S.ntasks - 1; i >= 0; i--) if(!strcmp(S.tasks[i]->name, n)) return S.tasks[i]; return NULL; }
static void *task_main(void *arg_){
  Task *t = arg_; pthread_mutex_lock(&GIL);
  Th th; memset(&th, 0, sizeof th); th.task = t; th.retv = Vu(); T = &th;
  jmp_buf jb; th.jb = &jb;
  if(!setjmp(jb)){
    if(t->every < 0) ex(t->body, t->sc);
    else for(;;){
      if(sleep_ms(t->every, 1)) break;
      Scope *ls = scope_new(t->sc); th.cur = ls; int st = ex(t->body, ls); scope_unref(ls);
      if(st == ST_STOP || st == ST_RET) break;
    }
  } else { char m[1100]; snprintf(m, sizeof m, "[%s] ERROR %s", t->name, th.err); out(m); }
  t->on = 0; nthreads--; pthread_mutex_unlock(&GIL); return NULL;
}
static void start_task(const char *name, SL *body, Scope *sc, int proc, int every){
  Task *old = task_find(name); if(old && old->on) lerr("A task is already running: %s", name);
  Task *t = calloc(1, sizeof *t); t->name = xs(name); t->on = 1; t->proc = proc; t->every = every; t->body = body; t->sc = sc;
  if(S.ntasks == S.ctasks){ S.ctasks = S.ctasks ? S.ctasks * 2 : 16; S.tasks = xr(S.tasks, S.ctasks * sizeof(Task *)); }
  S.tasks[S.ntasks++] = t; nthreads++;
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20);
  if(pthread_create(&th, &at, task_main, t)){ t->on = 0; nthreads--; lerr("Could not create thread"); }
}
static void killproc(int pid){ for(int i = 0; i < S.ntasks; i++) if(S.tasks[i]->proc == pid) S.tasks[i]->stop = 1; }
/* ---------------------------------------------------------------- acceso real al hardware */
static void need_hw(const char *w){ if(!S.hw) lerr("%s: real hardware access is disabled (run with --hw; usually needs root)", w); }
/* ---- permissions (v2.1): a program cannot touch pins, network or files outside its folder without an explicit flag ---- */
static void need_perm(int ok, const char *what, const char *flag){ if(!ok) lerr("%s: permission denied (run logl with %s)", what, flag); }
static char *abs_lex(const char *p){   /* absolute path, lexically normalized */
  if(p[0] == '/' || (isalpha((unsigned char)p[0]) && p[1] == ':')) return normpath(p);
  char cwd[4096]; if(!getcwd(cwd, sizeof cwd)) strcpy(cwd, "/");
  char *j = pjoin(cwd, p), *r = normpath(j); free(j); return r;
}
#ifdef _WIN32
static char *real_prefix(const char *p){   /* Windows: _fullpath + lexical check (symlinks/junctions NOT resolved). NOT TESTED on Windows. */
  char buf[4096]; if(!_fullpath(buf, p, sizeof buf)) return abs_lex(p);
  fixslash(buf); return normpath(buf);
}
#else
/* resolves symlinks in the part of the path that exists and appends the rest (a file that does not exist yet) */
static char *real_prefix(const char *p){
  char *cur = abs_lex(p), buf[4096], tail[4096], t2[4096]; tail[0] = 0;
  for(;;){
    if(realpath(cur, buf)){ Buf r = {0}; bs(&r, buf); bs(&r, tail); free(cur); return btake(&r); }
    char *sl = strrchr(cur, '/'); if(!sl) return cur;
    snprintf(t2, sizeof t2, "%s%s", sl, tail); snprintf(tail, sizeof tail, "%s", t2);
    if(sl == cur) cur[1] = 0; else *sl = 0;
  }
}
#endif
/* real path for a file operation: confined to --root unless --allow-disk (then it is the legacy path, unchanged) */
static char *fpath(const char *f, const char *who){
  char *p = pjoin(S.root_dir, f);
  if(S.allow_disk) return p;
  char *rp = real_prefix(p), *rr = real_prefix(S.root_dir); size_t n = strlen(rr);
  int inside = (n == 1 && rr[0] == '/') || (!strncasecmp(rp, rr, n) && (rp[n] == 0 || rp[n] == '/'));
  free(p); free(rr);
  if(!inside){ free(rp); lerr("%s: access outside the program folder is not allowed (run logl with --allow-disk)", who); }
  return rp;
}
/* ---- v2.1: per-pin state shared by the virtual and the real pins ---- */
typedef struct { int pwm, safe; double freq, duty, analog; } PinSt;   /* safe: 0 none, 1 low, 2 high */
static PinSt PST[64];
static int pin_watch[64];                 /* number of On:Pin handlers per pin */
static volatile int pwm_run[64];          /* real software-PWM thread running for this pin */
static void eq_push(const Ev *e);
static void do_watchdog(Stmt *x);
static void pinpoll_start(void);
static void pinpoll_watch(int n);
static void install_crash_handlers(void);

#ifdef _WIN32
/* En Windows no hay /dev/mem, /dev/gpiomem ni iopl: se dejan stubs que avisan. */
static int gpio_rd(int n){ (void)n; return 0; }
static void gpio_wr(int n, int v){ (void)n; (void)v; }
static void pwm_hw_start(int n){ (void)n; lerr("Pin: real PWM is not available on Windows"); }
static void pwm_hw_stop(int n){ (void)n; }
static void pinpoll_start(void){ lerr("Pin: real GPIO is not available on Windows"); }
static void pinpoll_watch(int n){ (void)n; }
static double adc_hw(int ch, int dev){ (void)ch; (void)dev; lerr("Pin: real ADC is not available on Windows"); }
static void do_reg(Stmt *x, const char *w){ (void)x; (void)w; lerr("Reg: real register access is not available on Windows"); }
static void pin_hw(int n, const char *c, const char *a1, int *res){ (void)n; (void)c; (void)a1; (void)res; lerr("Pin: real GPIO is not available on Windows"); }
static void do_port(Stmt *x, const char *w){ (void)x; (void)w; lerr("Port: I/O ports are not available on Windows"); }
#else
static RMap *rm_find(const char *id){ for(int i = 0; i < S.nrm; i++) if(S.rm[i].id && !strcmp(S.rm[i].id, id)) return &S.rm[i]; lerr("Reg: window not mapped: %s", id); }
static void do_reg(Stmt *x, const char *w){
  need_hw("Reg");
  const char *id = og(x, "id"); if(!id || !*id) lerr("Reg: missing Id");
  if(!strcmp(w, "map")){
    const char *a = og(x, "addr"), *l = og(x, "len"), *d = og(x, "dev");
    ull addr = a ? (ull)evi(a) : 0; size_t len = l ? (size_t)evi(l) : 4096; if(!len || len > (1u << 28)) lerr("Reg: invalid Len");
    if(S.nrm >= 16) lerr("Reg: too many mapped windows");
    const char *dev = d && *d ? d : "/dev/mem";
    int fd = open(dev, O_RDWR | O_SYNC); if(fd < 0) lerr("Reg: could not open %s: %s", dev, strerror(errno));
    long pg = sysconf(_SC_PAGESIZE); ull off = addr & ~(ull)(pg - 1); size_t delta = addr - off, ml = len + delta;
    void *m = mmap(NULL, ml, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
    if(m == MAP_FAILED){ int e = errno; close(fd); lerr("Reg: mmap failed at 0x%llx: %s", addr, strerror(e)); }
    for(int i = 0; i < S.nrm; i++) if(S.rm[i].id && !strcmp(S.rm[i].id, id)) lerr("Reg: window %s already exists", id);
    RMap *r = &S.rm[S.nrm++]; r->id = xs(id); r->fd = fd; r->map = m; r->maplen = ml; r->base = (unsigned char *)m + delta; r->len = len;
    return;
  }
  RMap *r = rm_find(id);
  if(!strcmp(w, "unmap")){ munmap(r->map, r->maplen); close(r->fd); free(r->id); r->id = NULL; return; }
  const char *o = og(x, "off"), *sz = og(x, "size");
  ull off = o ? (ull)evi(o) : 0; int bits = sz ? (int)evi(sz) : 32;
  if(bits != 8 && bits != 16 && bits != 32 && bits != 64) lerr("Reg: Size must be 8, 16, 32 or 64");
  int by = bits / 8; if(off + by > r->len) lerr("Reg: offset outside the window (0x%llx)", off); if(off % by) lerr("Reg: misaligned offset");
  volatile unsigned char *p = r->base + off; ull cur = 0;
  switch(bits){ case 8: cur = *(volatile uint8_t *)p; break; case 16: cur = *(volatile uint16_t *)p; break; case 32: cur = *(volatile uint32_t *)p; break; default: cur = *(volatile uint64_t *)p; }
  if(!strcmp(w, "read")){ into(x, Vn((double)cur)); return; }
  const char *vs_ = og(x, "value"); if(!vs_) lerr("Reg: missing Value");
  ull v = (ull)dint(evd(vs_)), nv;
  if(!strcmp(w, "write")) nv = v; else if(!strcmp(w, "set")) nv = cur | v; else if(!strcmp(w, "clear")) nv = cur & ~v; else if(!strcmp(w, "toggle")) nv = cur ^ v;
  else lerr("Reg: use Map, Read, Write, Set, Clear, Toggle or Unmap");
  switch(bits){ case 8: *(volatile uint8_t *)p = (uint8_t)nv; break; case 16: *(volatile uint16_t *)p = (uint16_t)nv; break; case 32: *(volatile uint32_t *)p = (uint32_t)nv; break; default: *(volatile uint64_t *)p = nv; }
}
static void do_port(Stmt *x, const char *w){
  need_hw("Port");
#if defined(__x86_64__) || defined(__i386__)
  const char *pt = og(x, "port"), *sz = og(x, "size"); if(!pt) lerr("Port: missing Port");
  ll port = evi(pt); int bits = sz ? (int)evi(sz) : 8;
  if(port < 0 || port > 0xFFFF) lerr("Port: port out of range");
  if(bits != 8 && bits != 16 && bits != 32) lerr("Port: Size must be 8, 16 or 32");
#ifdef SYS_iopl
  if(!S.ioperm_done){ if(syscall(SYS_iopl, 3) != 0) lerr("Port: iopl failed: %s (you need root)", strerror(errno)); S.ioperm_done = 1; }
#else
  lerr("Port: iopl is not available on this system");
#endif
  unsigned short p = (unsigned short)port;
  if(!strcmp(w, "in")){
    uint32_t v = 0;
    if(bits == 8){ unsigned char b; __asm__ volatile("inb %1,%0" : "=a"(b) : "Nd"(p)); v = b; }
    else if(bits == 16){ unsigned short b; __asm__ volatile("inw %1,%0" : "=a"(b) : "Nd"(p)); v = b; }
    else { uint32_t b; __asm__ volatile("inl %1,%0" : "=a"(b) : "Nd"(p)); v = b; }
    into(x, Vn(v));
  } else if(!strcmp(w, "out")){
    const char *vs_ = og(x, "value"); if(!vs_) lerr("Port: missing Value"); uint32_t v = (uint32_t)evi(vs_);
    if(bits == 8) __asm__ volatile("outb %0,%1" : : "a"((unsigned char)v), "Nd"(p));
    else if(bits == 16) __asm__ volatile("outw %0,%1" : : "a"((unsigned short)v), "Nd"(p));
    else __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p));
  } else lerr("Port: use In or Out");
#else
  (void)x; (void)w; lerr("Port: only available on x86");
#endif
}
/* GPIO real de Raspberry Pi 0-4 (BCM283x) via /dev/gpiomem */
static volatile uint32_t *gpio_map(void){
  if(S.gpio) return S.gpio;
  int fd = open("/dev/gpiomem", O_RDWR | O_SYNC); if(fd < 0) lerr("Pin: could not open /dev/gpiomem: %s", strerror(errno));
  void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); close(fd);
  if(m == MAP_FAILED) lerr("Pin: mmap failed: %s", strerror(errno));
  return S.gpio = (volatile uint32_t *)m;
}
/* Level read/write used by pin_hw, the PWM threads, the edge poller and the watchdog. They never call lerr (safe in any thread).
 * --fake-gpio replaces the registers with an array in RAM so the whole real-hardware path can be tested without a board. */
static uint8_t fake_lv[64];
static int gpio_rd(int n){ if(S.fakegpio) return fake_lv[n]; volatile uint32_t *g = S.gpio; return g ? (int)((g[0x34 / 4 + n / 32] >> (n % 32)) & 1) : 0; }
static void gpio_wr(int n, int v){ if(S.fakegpio){ fake_lv[n] = (uint8_t)v; return; } volatile uint32_t *g = S.gpio; if(g) g[(v ? 0x1C : 0x28) / 4 + n / 32] = 1u << (n % 32); }
static void pin_hw(int n, const char *c, const char *a1, int *res){
  need_perm(S.allow_pins, "Pin", "--allow-pins");
  if(n > 53) lerr("Pin: real GPIO supports 0-53");
  volatile uint32_t *g = S.fakegpio ? NULL : gpio_map(); int sh = (n % 10) * 3;
  if(!strcmp(c, "mode")){ if(g){ uint32_t f = g[n / 10] & ~(7u << sh); if(a1 && !strcasecmp(a1, "out")) f |= 1u << sh; g[n / 10] = f; } }
  else if(!strcmp(c, "set")){ int hi = a1 && (!strcasecmp(a1, "high") || !strcmp(a1, "1")); gpio_wr(n, hi); }
  else if(!strcmp(c, "toggle")) gpio_wr(n, !gpio_rd(n));
  else if(!strcmp(c, "read")) *res = gpio_rd(n);
}
/* software PWM: one thread per pin toggles the output. Jitter is typically 50-500 us on a normal Linux kernel (not hard real time),
 * so it is fine for LEDs, servos (50 Hz) and slow motors, not for audio or precise timing. Limited to 1000 Hz. */
static pthread_t pwm_th[64];
static void pwm_sleep(int n, double sec){
  while(sec > 0 && pwm_run[n]){
    double c = sec > 0.005 ? 0.005 : sec; struct timespec ts; ts.tv_sec = 0; ts.tv_nsec = (long)(c * 1e9); nanosleep(&ts, NULL); sec -= c;
  }
}
static void *pwm_main(void *a){
  int n = (int)(intptr_t)a;
  while(pwm_run[n]){
    double f = PST[n].freq > 0 ? PST[n].freq : 1, d = PST[n].duty, per = 1.0 / f;
    if(d <= 0){ gpio_wr(n, 0); pwm_sleep(n, per < 0.02 ? per : 0.02); }
    else if(d >= 100){ gpio_wr(n, 1); pwm_sleep(n, per < 0.02 ? per : 0.02); }
    else { gpio_wr(n, 1); pwm_sleep(n, per * d / 100.0); gpio_wr(n, 0); pwm_sleep(n, per * (100.0 - d) / 100.0); }
  }
  return NULL;
}
static void pwm_hw_start(int n){ if(pwm_run[n]) return; pwm_run[n] = 1; if(pthread_create(&pwm_th[n], NULL, pwm_main, (void *)(intptr_t)n)){ pwm_run[n] = 0; lerr("Pin: could not start the PWM thread"); } }
static void pwm_hw_stop(int n){ if(pwm_run[n]){ pwm_run[n] = 0; pthread_join(pwm_th[n], NULL); } gpio_wr(n, 0); }
/* edge detection on real pins: a thread polls the watched pins every ~50 us. Edges shorter than that are missed, and it uses a little CPU.
 * (A kernel GPIO-event interface would be better; this one needs no extra libraries and works with the same register access.) */
static volatile int poll_run; static pthread_t poll_th; static int poll_last[64];
static void push_edge(int n, int v);
static void *pinpoll_main(void *a){
  (void)a;
  while(poll_run){
    for(int n = 0; n < 54; n++) if(pin_watch[n]){ int v = gpio_rd(n); if(poll_last[n] < 0) poll_last[n] = v; else if(v != poll_last[n]){ poll_last[n] = v; push_edge(n, v); } }
    usleep(50);
  }
  return NULL;
}
static void pinpoll_watch(int n){ poll_last[n] = gpio_rd(n); }   /* reference level read synchronously, so the first edge is never lost */
static void pinpoll_start(void){ static int init; if(!init){ for(int i = 0; i < 64; i++) poll_last[i] = -1; init = 1; } if(poll_run) return; poll_run = 1; if(pthread_create(&poll_th, NULL, pinpoll_main, NULL)){ poll_run = 0; lerr("Pin: could not start edge detection"); } }
/* real ADC through the Linux IIO subsystem: /sys/bus/iio/devices/iio:deviceD/in_voltageC_raw (boards with an ADC or an ADS1115/MCP3008 driver) */
static double adc_hw(int ch, int dev){
  if(S.fakegpio) return floor(PST[ch].analog / 3.3 * 1023.0 + 0.5);
#ifdef __linux__
  char path[160]; snprintf(path, sizeof path, "/sys/bus/iio/devices/iio:device%d/in_voltage%d_raw", dev, ch);
  FILE *f = fopen(path, "r"); if(!f) lerr("Pin: ADC: could not open %s: %s (is an IIO ADC driver loaded?)", path, strerror(errno));
  long v = 0; int ok = fscanf(f, "%ld", &v) == 1; fclose(f); if(!ok) lerr("Pin: ADC: could not read %s", path);
  return (double)v;
#else
  (void)ch; (void)dev; lerr("Pin: real ADC is only available on Linux");
#endif
}
#endif

/* pin(n) in expressions: virtual state, or the real GPIO level with --hw (needs --allow-pins) */
static int pin_level(int n){
  if(n < 0 || n >= 64) lerr("Pin out of range (0-63)");
  if(S.hw){ int res = -1; pin_hw(n, "read", NULL, &res); S.pins[n] = res; return res; }
  if(PST[n].pwm){ double ph = fmod((now() - S.t0) * PST[n].freq, 1.0); return ph * 100.0 < PST[n].duty; }   /* virtual PWM: level follows the clock */
  return S.pins[n];
}

/* informacion del sistema real (para Sys) */
static void sys_host(Dict *D){
#ifdef _WIN32
  dset(D, "uid", Vn(0)); dset(D, "is_root", Vb(0));
  SYSTEM_INFO si; GetSystemInfo(&si);
  MEMORYSTATUSEX ms; memset(&ms, 0, sizeof ms); ms.dwLength = sizeof ms; GlobalMemoryStatusEx(&ms);
  char host[256] = "windows"; DWORD hl = sizeof host; GetComputerNameA(host, &hl);
  dset(D, "real_cpus", Vn((double)si.dwNumberOfProcessors));
  dset(D, "real_ram_mb", Vn((double)(ms.ullTotalPhys / 1048576)));
  dset(D, "hostname", Vs(host)); dset(D, "os", Vs("Windows"));
  dset(D, "arch", Vs(si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x86_64" : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "arm64" : "x86"));
#else
  struct utsname u; uname(&u);
  dset(D, "uid", Vn(getuid())); dset(D, "is_root", Vb(geteuid() == 0));
  dset(D, "real_cpus", Vn((double)sysconf(_SC_NPROCESSORS_ONLN)));
#ifdef __APPLE__
  { uint64_t mem = 0; size_t ml = sizeof mem; if(sysctlbyname("hw.memsize", &mem, &ml, NULL, 0) != 0) mem = 0; dset(D, "real_ram_mb", Vn((double)(mem / 1048576))); }
#else
  dset(D, "real_ram_mb", Vn((double)((double)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE) / 1048576)));
#endif
  dset(D, "hostname", Vs(u.nodename)); dset(D, "os", Vs(u.sysname)); dset(D, "arch", Vs(u.machine));
#endif
}


/* ================================================================ Log- bare-metal toolkit: Ram, Cpu, Irq, Pci, Dev, Admin (all need --hw except Cpu:Id/Tick and Irq) */
static double od(Stmt *x, const char *k, double d);
static char *os_(Stmt *x, const char *k);
static void setvar(const char *name, Val v){
  if(!name || !*name){ vdrop(v); return; }
  if(!shas(T->cur, name)){ vdrop(v); lerr("Undeclared variable: %s", name); }
  ssetv(T->cur, name, v);
}
/* 64-bit helpers: Into gets a number (exact up to 2^53); Lo / Hi variables receive the exact 32-bit halves */
static void u64out(Stmt *x, ull v){
  into(x, Vn((double)v));
  const char *lo = og(x, "lo"), *hi = og(x, "hi");
  if(lo && *lo) setvar(lo, Vn((double)(uint32_t)v));
  if(hi && *hi) setvar(hi, Vn((double)(uint32_t)(v >> 32)));
}
static ull u64in(Stmt *x){
  const char *lo = og(x, "lo"), *hi = og(x, "hi"), *v = og(x, "value");
  if((lo && *lo) || (hi && *hi)) return ((ull)(uint32_t)(hi && *hi ? evi(hi) : 0) << 32) | (uint32_t)(lo && *lo ? evi(lo) : 0);
  if(!v) lerr("missing Value (or Lo and Hi)");
  double d = evd(v); return d < 0 ? (ull)(ll)d : (ull)d;
}
static void lowop(Stmt *x, char *op, size_t n){ snprintf(op, n, "%s", hw_(x, 1)); for(char *c = op; *c; c++) *c = (char)tolower((unsigned char)*c); }

/* ---- guarded access to real memory: a bad address becomes a Log error instead of a crash ---- */
#ifndef _WIN32
static sigjmp_buf SEGV_JB; static volatile int SEGV_ON; static int guard_done;
static void guard_h(int s){ if(SEGV_ON) siglongjmp(SEGV_JB, 1); signal(s, SIG_DFL); raise(s); }
static void guard_install(void){
  if(guard_done) return; guard_done = 1;
  struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = guard_h; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_NODEFER;
  sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGFPE, &sa, NULL);
#ifdef SIGBUS
  sigaction(SIGBUS, &sa, NULL);
#endif
}
static int real_copy(void *dst, const void *src, size_t n){
  SEGV_ON = 1; if(sigsetjmp(SEGV_JB, 1)){ SEGV_ON = 0; return -1; }
  volatile unsigned char *d = (volatile unsigned char *)dst; const volatile unsigned char *s = (const volatile unsigned char *)src;
  if(d <= s) for(size_t i = 0; i < n; i++) d[i] = s[i]; else for(size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
  SEGV_ON = 0; return 0;
}
#else
static void guard_install(void){}
static int real_copy(void *dst, const void *src, size_t n){ if(IsBadReadPtr(src, n) || IsBadWritePtr(dst, n)) return -1; memmove(dst, src, n); return 0; }
#endif
#define UA(v) ((uintptr_t)(ull)(v))
static struct { void *p; size_t n; } RAL[256]; static int nral;

static void do_ram(Stmt *x){
  need_hw("Ram"); guard_install();
  char op[16]; lowop(x, op, sizeof op);
  const char *as = og(x, "addr"); uintptr_t addr = as ? UA(evi(as)) : 0;
  if(!strcmp(op, "alloc")){
    ll n = evi(og(x, "size") ? og(x, "size") : "4096"); if(n <= 0 || n > (1LL << 32)) lerr("Ram:Alloc: invalid Size");
    if(nral >= 256) lerr("Ram:Alloc: too many blocks (max 256)");
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, (SIZE_T)n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); if(!p) lerr("Ram:Alloc: the system refused the memory");
#else
#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif
    void *p = mmap(NULL, (size_t)n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); if(p == MAP_FAILED) lerr("Ram:Alloc: %s", strerror(errno));
#endif
    RAL[nral].p = p; RAL[nral].n = (size_t)n; nral++; into(x, Vn((double)(uintptr_t)p));
  } else if(!strcmp(op, "free")){
    int k = -1; for(int i = 0; i < nral; i++) if((uintptr_t)RAL[i].p == addr) k = i;
    if(k < 0) lerr("Ram:Free: 0x%llx is not a block returned by Ram:Alloc", (ull)addr);
#ifdef _WIN32
    VirtualFree(RAL[k].p, 0, MEM_RELEASE);
#else
    munmap(RAL[k].p, RAL[k].n);
#endif
    RAL[k] = RAL[--nral];
  } else if(!strcmp(op, "read") || !strcmp(op, "write")){
    const char *sz = og(x, "size"); int n = sz ? (int)evi(sz) : 4; if(n != 1 && n != 2 && n != 4 && n != 8) lerr("Ram: Size must be 1, 2, 4 or 8");
    unsigned char buf[8] = {0};
    if(!strcmp(op, "read")){
      if(real_copy(buf, (void *)addr, (size_t)n)) lerr("Ram:Read: invalid address 0x%llx", (ull)addr);
      ull v = 0; for(int i = n - 1; i >= 0; i--) v = (v << 8) | buf[i]; u64out(x, v);
    } else {
      ull v = u64in(x); for(int i = 0; i < n; i++) buf[i] = (unsigned char)(v >> (8 * i));
      if(real_copy((void *)addr, buf, (size_t)n)) lerr("Ram:Write: invalid address 0x%llx (or read-only memory)", (ull)addr);
    }
  } else if(!strcmp(op, "copy")){
    const char *f = og(x, "from"), *t = og(x, "to"), *l = og(x, "len"); if(!f || !t || !l) lerr("Ram:Copy needs From, To and Len");
    ll n = evi(l); uintptr_t src = UA(evi(f)), dst = UA(evi(t)); if(n < 0) lerr("Ram:Copy: invalid Len");
    if(real_copy((void *)dst, (void *)src, (size_t)n)) lerr("Ram:Copy: invalid address");
  } else if(!strcmp(op, "load") || !strcmp(op, "store")){
    const char *l = og(x, "len"); if(!as || !l) lerr("Ram:%s needs Addr and Len", hw_(x, 1));
    ll n = evi(l); int ld = !strcmp(op, "load"); const char *em = og(x, ld ? "from" : "to"); ll e = em ? evi(em) : 0;
    if(n < 0) lerr("Ram:%s: invalid Len", hw_(x, 1)); if(n){ mc(e); mc(e + n - 1); }
    int bad = ld ? real_copy((void *)addr, S.MEM + e, (size_t)n) : real_copy(S.MEM + e, (void *)addr, (size_t)n);
    if(bad) lerr("Ram:%s: invalid address 0x%llx", hw_(x, 1), (ull)addr);
  } else if(!strcmp(op, "protect")){
    const char *l = og(x, "len"), *m = og(x, "mode"); if(!as || !l || !m) lerr("Ram:Protect needs Addr, Len and Mode (r, w, x)");
    int r = strchr(m, 'r') != NULL, w = strchr(m, 'w') != NULL, xx = strchr(m, 'x') != NULL; ll n = evi(l);
#ifdef _WIN32
    DWORD np = xx ? (w ? PAGE_EXECUTE_READWRITE : r ? PAGE_EXECUTE_READ : PAGE_EXECUTE) : (w ? PAGE_READWRITE : r ? PAGE_READONLY : PAGE_NOACCESS), old;
    if(!VirtualProtect((void *)addr, (SIZE_T)n, np, &old)) lerr("Ram:Protect failed");
#else
    long pg = sysconf(_SC_PAGESIZE); uintptr_t a0 = addr & ~(uintptr_t)(pg - 1);
    if(mprotect((void *)a0, (size_t)n + (addr - a0), (r ? PROT_READ : 0) | (w ? PROT_WRITE : 0) | (xx ? PROT_EXEC : 0))) lerr("Ram:Protect: %s", strerror(errno));
#endif
    if(xx) __builtin___clear_cache((char *)addr, (char *)addr + n);
  } else lerr("Ram: use Alloc, Free, Read, Write, Copy, Load, Store or Protect");
}

/* ---- Cpu ---- */
static void do_cpu(Stmt *x){
  char op[16]; lowop(x, op, sizeof op);
  if(!strcmp(op, "id")){
#if defined(__x86_64__) || defined(__i386__)
    unsigned leaf = (unsigned)evi(og(x, "leaf") ? og(x, "leaf") : "0"), sub = (unsigned)evi(og(x, "sub") ? og(x, "sub") : "0"), a, b, c, d;
    __cpuid_count(leaf, sub, a, b, c, d);
    char tx[17], vn[13]; unsigned w[4] = {a, b, c, d};
    for(int i = 0; i < 16; i++){ unsigned char ch = (unsigned char)(w[i / 4] >> (8 * (i % 4))); tx[i] = (ch >= 32 && ch < 127) ? (char)ch : '.'; } tx[16] = 0;
    unsigned vw[3] = {b, d, c}; for(int i = 0; i < 12; i++) vn[i] = (char)(vw[i / 4] >> (8 * (i % 4))); vn[12] = 0;
    static const char *RN[] = {"eax", "ebx", "ecx", "edx"};                 /* Eax;a  Ebx;b  Ecx;c  Edx;d  -> variable names */
    for(int i = 0; i < 4; i++){ const char *nm = og(x, RN[i]); if(nm && *nm) setvar(nm, Vn(w[i])); }
    const char *nm = og(x, "vendor"); if(nm && *nm) setvar(nm, Vs(vn));       /* leaf 0: "GenuineIntel", "AuthenticAMD"... */
    nm = og(x, "text"); if(nm && *nm) setvar(nm, Vs(tx));                      /* the 16 bytes as text (leaves 0x80000002-4: brand name) */
#else
    (void)x; lerr("Cpu:Id: only available on x86 processors");
#endif
  } else if(!strcmp(op, "tick")){
    ull t;
#if defined(__x86_64__) || defined(__i386__)
    t = (ull)__rdtsc();
#elif defined(__aarch64__)
    { ull v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); t = v; }
#else
    t = (ull)(now() * 1e9);
#endif
    u64out(x, t);
  } else if(!strcmp(op, "call")){
    need_hw("Cpu:Call"); guard_install();
    const char *as = og(x, "addr"); if(!as) lerr("Cpu:Call needs Addr"); uintptr_t addr = UA(evi(as)); ll arg = evi(og(x, "arg") ? og(x, "arg") : "0");
    typedef long long (*Fn1)(long long); Fn1 fn = (Fn1)addr; volatile long long r = 0;
#ifndef _WIN32
    SEGV_ON = 1; if(sigsetjmp(SEGV_JB, 1)){ SEGV_ON = 0; lerr("Cpu:Call: the code at 0x%llx crashed (invalid instruction or memory access)", (ull)addr); }
    r = fn(arg); SEGV_ON = 0;
#else
    if(IsBadCodePtr((FARPROC)addr)) lerr("Cpu:Call: invalid address 0x%llx", (ull)addr);
    r = fn(arg);
#endif
    into(x, Vn((double)r));
  } else if(!strcmp(op, "msr")){
    need_hw("Cpu:Msr");
#if defined(__linux__)
    int core = (int)evi(og(x, "core") ? og(x, "core") : "0"); const char *rg = og(x, "reg"); if(!rg) lerr("Cpu:Msr needs Reg");
    char path[64]; snprintf(path, sizeof path, "/dev/cpu/%d/msr", core); int wr = og(x, "value") || og(x, "lo") || og(x, "hi");
    int fd = open(path, wr ? O_RDWR : O_RDONLY); if(fd < 0) lerr("Cpu:Msr: could not open %s: %s (needs root and: modprobe msr)", path, strerror(errno));
    off_t off = (off_t)evi(rg); ull v = 0; int bad;
    if(wr){ v = u64in(x); bad = pwrite(fd, &v, 8, off) != 8; } else { bad = pread(fd, &v, 8, off) != 8; }
    int e = errno; close(fd); if(bad) lerr("Cpu:Msr: access to that register failed: %s", strerror(e));
    if(!wr) u64out(x, v);
#else
    (void)x; lerr("Cpu:Msr: only available on Linux");
#endif
  } else lerr("Cpu: use Id, Tick, Call or Msr");
}

/* ---- Irq: interrupt vector table (emulated), real signals and timers can raise vectors ---- */
static struct { char *fn[256]; volatile unsigned char pend[256]; volatile int any, on, in; volatile int tmr[256]; } IRQ = {{0}, {0}, 0, 1, 0, {0}};
static void irq_call(const char *name, int n){
  Fn *f = fn_get(stop_(S.root), name);
  if(!f){ char m[300]; snprintf(m, sizeof m, "[irq %d] ERROR function not defined: %s", n, name); out(m); return; }
  Scope *volatile loc = scope_new(f->sc); Scope *volatile cur = T->cur;
  if(f->x->a.n >= 1) sdecl(loc, f->x->a.v[0], Vn(n), -1);
  jmp_buf jb, *old = T->jb; T->jb = &jb;
  if(!setjmp(jb)){ ex(&f->x->body, loc); vdrop(T->retv); T->retv = Vu(); }
  else { char m[1100]; snprintf(m, sizeof m, "[irq %d] ERROR %s", n, T->err); out(m); T->depth = 0; }
  T->jb = old; T->cur = cur; scope_unref(loc);
}
static void irq_deliver(void);
static void irq_poll(void){ if(IRQ.any && IRQ.on) irq_deliver(); }
static void irq_deliver(void){
  if(IRQ.in) return; IRQ.in = 1; IRQ.any = 0;
  for(int n = 0; n < 256; n++) if(IRQ.pend[n]){ IRQ.pend[n] = 0; if(IRQ.fn[n]) irq_call(IRQ.fn[n], n); }
  IRQ.in = 0;
}
#ifndef _WIN32
static volatile int SIGVEC[65];
static void irq_sig(int s){ int v = (s >= 0 && s < 65) ? SIGVEC[s] : -1; if(v >= 0){ IRQ.pend[v] = 1; IRQ.any = 1; } }
#endif
static void *irq_tmr(void *a){
  int v = (int)(intptr_t)a;
  while(IRQ.tmr[v] > 0 && !S.stop){ usleep((unsigned)IRQ.tmr[v] * 1000u); if(IRQ.tmr[v] > 0){ IRQ.pend[v] = 1; IRQ.any = 1; } }
  return NULL;
}
static void do_irq(Stmt *x){
  char op[16]; lowop(x, op, sizeof op);
  if(!strcmp(op, "enable")){ IRQ.on = 1; if(IRQ.any) irq_deliver(); return; }
  if(!strcmp(op, "disable")){ IRQ.on = 0; return; }
  const char *ns = og(x, "n"); if(!ns) lerr("Irq:%s needs N (vector 0-255)", hw_(x, 1));
  ll n = evi(ns); if(n < 0 || n > 255) lerr("Irq: N must be between 0 and 255");
  if(!strcmp(op, "set")){
    char *f = os_(x, "call"); if(!f || !*f) lerr("Irq:Set needs Call (the name of a Def function)");
    free(IRQ.fn[n]); IRQ.fn[n] = f;
  } else if(!strcmp(op, "off")){
    free(IRQ.fn[n]); IRQ.fn[n] = NULL; IRQ.pend[n] = 0; IRQ.tmr[n] = 0;
  } else if(!strcmp(op, "raise")){
    IRQ.pend[n] = 1; IRQ.any = 1; if(IRQ.on) irq_deliver();
  } else if(!strcmp(op, "timer")){
    int ms = (int)od(x, "ms", 0);
    if(ms <= 0){ IRQ.tmr[n] = 0; return; }
    int was = IRQ.tmr[n]; IRQ.tmr[n] = ms;
    if(!was){ pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20); pthread_create(&th, &at, irq_tmr, (void *)(intptr_t)n); }
  } else if(!strcmp(op, "signal")){
#ifndef _WIN32
    const char *sg = og(x, "sig"); if(!sg) lerr("Irq:Signal needs Sig (USR1, USR2, HUP or ALRM)");
    int s = !strcasecmp(sg, "usr1") ? SIGUSR1 : !strcasecmp(sg, "usr2") ? SIGUSR2 : !strcasecmp(sg, "hup") ? SIGHUP : !strcasecmp(sg, "alrm") ? SIGALRM : -1;
    if(s < 0) lerr("Irq:Signal: Sig must be USR1, USR2, HUP or ALRM");
    SIGVEC[s] = (int)n; signal(s, irq_sig);
#else
    lerr("Irq:Signal: not available on Windows");
#endif
  } else lerr("Irq: use Set, Off, Raise, Enable, Disable, Timer or Signal");
}

/* ---- Pci (Linux sysfs) ---- */
static void do_pci(Stmt *x){
  need_hw("Pci"); char op[16]; lowop(x, op, sizeof op);
#ifdef __linux__
  if(!strcmp(op, "list")){
    DIR *d = opendir("/sys/bus/pci/devices"); if(!d) lerr("Pci:List: this system has no /sys/bus/pci");
    Val l = Vl(); struct dirent *e;
    while((e = readdir(d))){
      if(e->d_name[0] == '.') continue;
      static const char *F[] = {"vendor", "device", "class", NULL}; Buf ln = {0}; bs(&ln, e->d_name);
      for(int i = 0; F[i]; i++){ char p[300]; snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/%s", e->d_name, F[i]); size_t n; char *t = readfile(p, &n); char *s2 = t ? strip_dup(t) : xs("?"); bc(&ln, ' '); bs(&ln, s2); free(s2); free(t); }
      char *lt = btake(&ln); lpush(LP(l), Vs(lt)); free(lt);          /* "0000:00:1f.3 0x8086 0x7a04 0x060100" */
    }
    closedir(d); into(x, l); return;
  }
  int seg = (int)od(x, "seg", 0), bus = (int)od(x, "bus", 0), dev = (int)od(x, "dev", 0), fn = (int)od(x, "fn", 0), off = (int)od(x, "off", 0), sz = (int)od(x, "size", 4);
  if(sz != 1 && sz != 2 && sz != 4) lerr("Pci: Size must be 1, 2 or 4");
  char path[128]; snprintf(path, sizeof path, "/sys/bus/pci/devices/%04x:%02x:%02x.%d/config", seg, bus, dev, fn);
  int wr = !strcmp(op, "write"); if(!wr && strcmp(op, "read")) lerr("Pci: use List, Read or Write");
  int fd = open(path, wr ? O_RDWR : O_RDONLY); if(fd < 0) lerr("Pci: could not open %s: %s", path, strerror(errno));
  uint32_t v = 0; int bad;
  if(wr){ v = (uint32_t)u64in(x); bad = pwrite(fd, &v, (size_t)sz, off) != sz; } else bad = pread(fd, &v, (size_t)sz, off) != sz;
  int e2 = errno; close(fd); if(bad) lerr("Pci: access failed: %s", strerror(e2));
  if(!wr) into(x, Vn((double)v));
#else
  (void)x; (void)op; lerr("Pci: only available on Linux");
#endif
}

/* ---- Dev: real devices and disk images (raw sectors) ---- */
#ifndef _WIN32
static struct { char *id; int fd; } DEVT[16];
static int dev_find(const char *id){ for(int i = 0; i < 16; i++) if(DEVT[i].id && !strcmp(DEVT[i].id, id)) return i; lerr("Dev: not open: %s", id); }
static void do_dev(Stmt *x){
  need_hw("Dev"); char op[16]; lowop(x, op, sizeof op);
  const char *id = og(x, "id"); if(!id || !*id) lerr("Dev: missing Id");
  if(!strcmp(op, "open")){
    char *path = os_(x, "path"); if(!path || !*path) lerr("Dev:Open needs Path");
    const char *m = og(x, "mode"); if(!m || !*m) m = "r"; int w = strchr(m, 'w') != NULL, c = strchr(m, 'c') != NULL;
    struct stat st; int ex_ = stat(path, &st) == 0;
    if(w && ex_ && (S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode)) && !S.allowraw){ free(path); lerr("Dev:Open: writing to a device (disk, port...) is dangerous: run logl with --allow-raw to allow it"); }
    int slot = -1; for(int i = 0; i < 16; i++){ if(DEVT[i].id && !strcmp(DEVT[i].id, id)){ free(path); lerr("Dev: %s is already open", id); } if(!DEVT[i].id && slot < 0) slot = i; }
    if(slot < 0){ free(path); lerr("Dev: too many open devices (max 16)"); }
    int fd = open(path, (w ? (strchr(m, 'r') ? O_RDWR : O_WRONLY) : O_RDONLY) | (c ? O_CREAT : 0), 0644);
    if(fd < 0){ int e = errno; char *p2 = path; lerr("Dev:Open: could not open %s: %s", p2, strerror(e)); }
    free(path); DEVT[slot].id = xs(id); DEVT[slot].fd = fd; return;
  }
  int k = dev_find(id); int fd = DEVT[k].fd;
  if(!strcmp(op, "close")){ close(fd); free(DEVT[k].id); DEVT[k].id = NULL; return; }
  if(!strcmp(op, "size")){ off_t cur = lseek(fd, 0, SEEK_CUR), e = lseek(fd, 0, SEEK_END); lseek(fd, cur < 0 ? 0 : cur, SEEK_SET); if(e < 0) lerr("Dev:Size: %s", strerror(errno)); into(x, Vn((double)e)); return; }
  if(!strcmp(op, "ioctl")){
    const char *rq = og(x, "req"); if(!rq) lerr("Dev:Ioctl needs Req");
    int r = ioctl(fd, (unsigned long)evi(rq), (long)evi(og(x, "arg") ? og(x, "arg") : "0")); if(r < 0) lerr("Dev:Ioctl: %s", strerror(errno)); into(x, Vn(r)); return;
  }
  if(!strcmp(op, "read") || !strcmp(op, "write")){
    ll len = evi(og(x, "len") ? og(x, "len") : "0"), am = evi(og(x, "addr") ? og(x, "addr") : "0"); const char *of = og(x, "off");
    if(len < 0) lerr("Dev: invalid Len"); if(len){ mc(am); mc(am + len - 1); }
    ssize_t r;
    if(!strcmp(op, "read")) r = of ? pread(fd, S.MEM + am, (size_t)len, (off_t)evi(of)) : read(fd, S.MEM + am, (size_t)len);
    else r = of ? pwrite(fd, S.MEM + am, (size_t)len, (off_t)evi(of)) : write(fd, S.MEM + am, (size_t)len);
    if(r < 0) lerr("Dev:%s: %s", hw_(x, 1), strerror(errno));
    into(x, Vn((double)r)); return;
  }
  lerr("Dev: use Open, Read, Write, Size, Ioctl or Close");
}
#else
static void do_dev(Stmt *x){ (void)x; lerr("Dev: not available on Windows (use Host: for files)"); }
#endif

/* ---- Admin ---- */
static void do_admin(Stmt *x){
  need_hw("Admin"); char op[16]; lowop(x, op, sizeof op);
  if(!strcmp(op, "id")){
    double v[6];
#ifndef _WIN32
    v[0] = getuid(); v[1] = geteuid(); v[2] = getgid(); v[3] = getegid(); v[4] = geteuid() == 0;
#else
    v[0] = v[1] = v[2] = v[3] = v[4] = 0;
#endif
    v[5] = getpid(); static const char *AN[] = {"uid", "euid", "gid", "egid", "root", "pid"};   /* Uid;u  Root;r ... -> variable names */
    for(int i = 0; i < 6; i++){ const char *nm = og(x, AN[i]); if(nm && *nm) setvar(nm, Vn(v[i])); }
  } else if(!strcmp(op, "run")){
    need_perm(S.allowraw, "Admin:Run (runs system commands)", "--allow-raw");   /* v2.1 */
    char *cmd = os_(x, "cmd"); if(!cmd || !*cmd) lerr("Admin:Run needs Cmd");
    FILE *p = popen(cmd, "r"); free(cmd); if(!p) lerr("Admin:Run: could not start the command");
    Buf b = {0}; char t[4096]; size_t n; while((n = fread(t, 1, sizeof t, p)) > 0 && b.n < (1 << 20)) bcat(&b, t, (int)n);
    int st = pclose(p);
#ifndef _WIN32
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#else
    int code = st;
#endif
    char *o = btake(&b); Val ov = Vs(o); free(o); into(x, ov);
    const char *cv = og(x, "code"); if(cv && *cv) setvar(cv, Vn(code));
  } else if(!strcmp(op, "kill")){
#ifndef _WIN32
    const char *pd = og(x, "pid"); if(!pd) lerr("Admin:Kill needs Pid");
    if(kill((pid_t)evi(pd), (int)od(x, "sig", 15))) lerr("Admin:Kill: %s", strerror(errno));
#else
    lerr("Admin:Kill: not available on Windows");
#endif
  } else if(!strcmp(op, "nice")){
#ifndef _WIN32
    if(setpriority(PRIO_PROCESS, (id_t)od(x, "pid", 0), (int)od(x, "level", 0))) lerr("Admin:Nice: %s", strerror(errno));
#else
    lerr("Admin:Nice: not available on Windows");
#endif
  } else if(!strcmp(op, "chmod")){
    char *f = os_(x, "file"); const char *m = og(x, "mode"); if(!f || !m) lerr("Admin:Chmod needs File and Mode (octal, for example 0644)");
    char *p = fpath(f, "Admin:Chmod"); int r = chmod(p, (mode_t)strtol(m, NULL, 8)); int e = errno; free(p); free(f);
    if(r) lerr("Admin:Chmod: %s", strerror(e));
  } else lerr("Admin: use Id, Run, Kill, Nice or Chmod");
}

/* ---------------------------------------------------------------- variables y listas */
typedef struct { Val v; int i; } SI;
static int sicmp(const void *a, const void *b){
  const SI *x = a, *y = b; int xn = isnumv(x->v), yn = isnumv(y->v), r;
  if(xn && yn) r = x->v.u.n < y->v.u.n ? -1 : x->v.u.n > y->v.u.n;
  else if(xn != yn) r = xn ? -1 : 1;
  else { char *p = jstr(x->v), *q = jstr(y->v); r = strcmp(p, q); free(p); free(q); }
  return r ? r : x->i - y->i;
}
static void do_vs(Stmt *x, int k, Scope *sc){
  SV *h = &x->h; const char *n = h->v[h->n - 1];
  if(k == K_set && !shas(sc, n)) lerr("Undeclared variable: %s", n);
  int ty = (k == K_var && h->n > 2) ? typidx(h->v[1]) : (k == K_set ? sty(sc, n) : -1);
  const char *ix = og(x, "index"), *lst = og(x, "list"), *sz = og(x, "size"), *dc = og(x, "dict"), *ky = og(x, "key");
  Val v;
  if(k == K_var && dc){
    v = Vd(); SV p = {0}; char *t = strip_dup(dc); if(*t) sp_split(dc, &p); free(t);
    for(int i = 0; i < p.n; i++){ char *eq = strchr(p.v[i], '='); if(!eq) lerr("Dict: missing '=' in %s", p.v[i]); char *key = strip_n(p.v[i], eq - p.v[i]); dset(DP(v), key, ev(eq + 1)); free(key); }
  } else if(k == K_var && (lst || sz)){
    v = Vl();
    if(lst){ char *t = strip_dup(lst); if(*t){ SV p = {0}; sp_split(lst, &p); for(int i = 0; i < p.n; i++) lpush(LP(v), ev(p.v[i])); } free(t); }
    else { ll cnt = evi(sz); const char *fl = og(x, "fill"); for(ll i = 0; i < cnt; i++) lpush(LP(v), ev(fl && *fl ? fl : "0")); }
  } else v = valof(x);
  if(ky){
    Val o = sget(sc, n); if(o.t != T_DICT){ vdrop(o); vdrop(v); lerr("%s is not a dictionary", n); }
    char *key = fm(ky); dset(DP(o), key, v); free(key); vdrop(o); return;
  }
  if(ix){
    Val a = sget(sc, n); if(a.t != T_LIST){ vdrop(a); vdrop(v); lerr("%s is not a list", n); }
    SV p = {0}; sp_split(ix, &p); Val cur = a;
    for(int i = 0; i < p.n - 1; i++){ ll j = evi(p.v[i]); if(cur.t != T_LIST || j < 0 || j >= LP(cur)->n) lerr("Index out of range"); cur = LP(cur)->a[j]; }
    double li = evd(p.v[p.n - 1]);
    if(cur.t != T_LIST || li != floor(li) || li < 0 || li >= LP(cur)->n) lerr("Index out of range: %s", ix);
    Val nv = cv(ty, v); vdrop(LP(cur)->a[(int)li]); LP(cur)->a[(int)li] = nv; vdrop(a); return;
  }
  if(k == K_var) sdecl(sc, n, cv(ty, v), ty); else ssetv(sc, n, v);
}
/* Split:parts("Value;text","By;,")   or   Split("Text;a b c","Into;parts")
   Cuts a text into a list (the destination must be declared, e.g. Var:parts("List;")).
   By/Sep/On = separator (\\n and \\t allowed; none = any run of spaces), Limit;n = at most n pieces, Trim;1 = trim every piece, Skip;1 = drop empty pieces */
static void do_split(Stmt *x, Scope *sc){
  const char *dst = *hw_(x, 1) ? hw_(x, 1) : og(x, "into");
  if(!dst) lerr("Split needs a destination: Split:list(\"Value;text\",\"By;,\") or Split(\"Value;text\",\"Into;list\")");
  if(!shas(sc, dst)) lerr("Undeclared variable: %s (declare it first, for example Var:%s(\"List;\"))", dst, dst);
  Val v = valof(x); char *s = jstrdup_nl(v); vdrop(v);
  const char *bs0 = og(x, "by"); if(!bs0) bs0 = og(x, "sep"); if(!bs0) bs0 = og(x, "on");
  char *sep = NULL; if(bs0){ char *f = fm(bs0); Buf b = {0};
    for(char *p = f; *p; p++){ if(p[0] == '\\' && p[1] == 'n'){ bc(&b, '\n'); p++; } else if(p[0] == '\\' && p[1] == 't'){ bc(&b, '\t'); p++; } else bc(&b, *p); }
    free(f); sep = btake(&b); }
  const char *ts = og(x, "trim"), *ks = og(x, "skip"), *ls = og(x, "limit");
  int trim = ts && evi(ts), skip = ks && evi(ks); ll lim = ls ? evi(ls) : 0; int t = sty(sc, dst);
  Val l = Vl(); size_t sl = sep ? strlen(sep) : 0; const char *p = s; int n = 0;
  for(;;){
    const char *e; size_t len;
    if(sl){ e = (lim > 0 && n + 1 >= lim) ? NULL : strstr(p, sep); len = e ? (size_t)(e - p) : strlen(p); }
    else { while(*p && isspace((unsigned char)*p)) p++; if(!*p) break; e = p; if(lim > 0 && n + 1 >= lim) e = p + strlen(p); else while(*e && !isspace((unsigned char)*e)) e++; len = (size_t)(e - p); if(!*e) e = NULL; }
    char *piece = xsn(p, len);
    if(trim || !sl){ char *a = piece; while(*a && isspace((unsigned char)*a)) a++; size_t m = strlen(a); while(m && isspace((unsigned char)a[m - 1])) m--; char *q = xsn(a, m); free(piece); piece = q; }
    if(!(skip && !*piece)){ lpush(LP(l), cv(t, Vs(piece))); n++; }
    free(piece);
    if(!e) break; p = e + sl;
    if(!sl && !*p) break;
  }
  free(s); free(sep); ssetv(sc, dst, l);
}
static void do_lst(Stmt *x, int k, Scope *sc){
  const char *n = hw_(x, 1); int has = shas(sc, n); Val a = has ? sget(sc, n) : Vu();
  if(k == K_remove && a.t == T_DICT){ char *key = fm(og(x, "key") ? og(x, "key") : ""); dremove(DP(a), key); free(key); vdrop(a); return; }
  if(a.t != T_LIST){ vdrop(a); lerr("%s is not a list (declare it with Var:list(\"List;1,2,3\"))", n); }
  List *l = LP(a); int t = sty(sc, n);
  if(k == K_push) lpush(l, cv(t, valof(x)));
  else if(k == K_insert || k == K_remove){
    const char *ixs = og(x, "index"); if(!ixs) lerr("Missing Index"); ll i = evi(ixs);
    if(k == K_insert){
      if(i < 0 || i > l->n) lerr("Index out of range: %lld", i);
      Val v = cv(t, valof(x)); lpush(l, Vu()); memmove(&l->a[i + 1], &l->a[i], (l->n - 1 - i) * sizeof(Val)); l->a[i] = v;
    } else {
      if(i < 0 || i >= l->n) lerr("Index out of range: %lld", i);
      vdrop(l->a[i]); memmove(&l->a[i], &l->a[i + 1], (l->n - 1 - i) * sizeof(Val)); l->n--;
    }
  } else if(k == K_pop){ if(!l->n) lerr("The list is empty"); Val v = l->a[--l->n]; into(x, v); }
  else if(k == K_sort){
    SI *t2 = xm(l->n * sizeof(SI) + 1); for(int i = 0; i < l->n; i++){ t2[i].v = l->a[i]; t2[i].i = i; }
    qsort(t2, l->n, sizeof(SI), sicmp); for(int i = 0; i < l->n; i++) l->a[i] = t2[i].v; free(t2);
    const char *o = og(x, "order");
    if(o && !strncasecmp(o, "desc", 4)) for(int i = 0, j = l->n - 1; i < j; i++, j--){ Val tmp = l->a[i]; l->a[i] = l->a[j]; l->a[j] = tmp; }
  } else for(int i = l->n - 1; i > 0; i--){ int j = (int)(rnd() * (i + 1)); Val tmp = l->a[i]; l->a[i] = l->a[j]; l->a[j] = tmp; }
  vdrop(a);
}

/* ---------------------------------------------------------------- funciones y modulos */
static Mod *mod_alias(const char *al){ for(int i = 0; i < S.nal; i++) if(!strcmp(S.al[i].alias, al)) return S.al[i].m; return NULL; }
static int docall(Stmt *x, Scope *sc){
  SV *h = &x->h; Fn *f; const char *nm = hw_(x, 1); char full[256];
  if(h->n > 2){
    Mod *m = mod_alias(h->v[1]); if(!m) lerr("Module not imported: %s", h->v[1]);
    f = fn_get(stop_(m->sc), h->v[2]); snprintf(full, sizeof full, "%s:%s", h->v[1], h->v[2]); nm = full;
    if(!f) lerr("Function not defined in module %s: %s", h->v[1], h->v[2]);
  } else { f = fn_get(stop_(sc), h->v[1]); if(!f) lerr("Function not defined: %s", h->v[1]); }
  Stmt *fx = f->x; Scope *par = f->sc;
  if(x->a.n != fx->a.n) lerr("%s espera %d argumento(s) y recibio %d", nm, fx->a.n, x->a.n);
  Scope *loc = scope_new(par);
  Val av[x->a.n ? x->a.n : 1]; for(int i = 0; i < x->a.n; i++) av[i] = ev(x->a.v[i]);
  for(int i = 0; i < x->a.n; i++) sdecl(loc, fx->a.v[i], av[i], -1);
  if(++T->depth > 200){ T->depth = 0; lerr("Too much recursion (limit 200)"); }
  Val rv = Vu(); int st = ex(&fx->body, loc);
  if(st == ST_RET){ rv = T->retv; T->retv = Vu(); st = ST_OK; }
  T->depth = T->depth > 0 ? T->depth - 1 : 0; scope_unref(loc);
  if(st == ST_STOP || st == ST_BRK || st == ST_CNT){ vdrop(rv); return st; }
  T->cur = sc; into(x, rv); return ST_OK;
}
static void do_import(Stmt *x, Scope *sc){
  if(!x->q.n) lerr("Import needs a file: Import(\"lib/util.log+\",\"As;u\")");
  char *j = pjoin(S.path, x->q.v[0]); char *f = normpath(j); free(j);
  const char *frs = og(x, "from"); char *fr = lowerdup(frs && *frs ? frs : "host");
  const char *als = og(x, "as"); char alb[128];
  if(als && *als) snprintf(alb, sizeof alb, "%s", als);
  else { const char *b = strrchr(f, '/'); b = b ? b + 1 : f; snprintf(alb, sizeof alb, "%s", b); char *d = strrchr(alb, '.'); if(d) *d = 0; for(char *c = alb; *c; c++) if(!isalnum((unsigned char)*c) && *c != '_') *c = '_'; }
  if(!(isalpha((unsigned char)alb[0]) || alb[0] == '_')) lerr("Import: invalid alias: %s", alb);
  for(char *c = alb; *c; c++) if(!isalnum((unsigned char)*c) && *c != '_') lerr("Import: invalid alias: %s", alb);
  if(!strcmp(fr, "host")){   /* v2.3: if it is not next to the program, search LOGL_PATH (dirs separated by : or ;) and <folder of logl>/lib */
    char *pp = pjoin(S.root_dir, f); struct stat st0; int found = !stat(pp, &st0); free(pp);
    if(!found){
      Buf dirs = {0}; const char *lp = getenv("LOGL_PATH"); if(lp){ bs(&dirs, lp); bc(&dirs, ':'); }
      { char *ed = pdirname(S.argv0 ? S.argv0 : ""); char *l = pjoin(*ed ? ed : ".", "lib"); bs(&dirs, l); free(l); free(ed); }
      char *all = btake(&dirs), *sv = NULL;
      for(char *d = strtok_r(all, ":;", &sv); d && !found; d = strtok_r(NULL, ":;", &sv)){ char dd[4200]; if(d[0] != '/' && d[0] != '\\' && d[1] != ':'){ char cw[4096]; if(getcwd(cw, sizeof cw)) snprintf(dd, sizeof dd, "%s/%s", cw, d); else snprintf(dd, sizeof dd, "%s", d); } else snprintf(dd, sizeof dd, "%s", d);
        char *j2 = pjoin(dd, x->q.v[0]), *alt = normpath(j2); free(j2); struct stat s2; if(!stat(alt, &s2) && S_ISREG(s2.st_mode)){ free(f); f = alt; found = 1; } else free(alt); }
      free(all);
    }
  }
  Mod *m = NULL; for(int i = 0; i < S.nmods; i++) if(!strcmp(S.mods[i].file, f)) m = &S.mods[i];
  if(!m){
    SL *nodes = load(f, fr); if(S.nmods >= 64) lerr("Too many modules");
    m = &S.mods[S.nmods++]; m->file = f; m->sc = scope_new(NULL);
    reg_defs(nodes, m->sc, m->sc);
    char *p0 = S.path; S.path = pdirname(f); ex(nodes, m->sc); S.path = p0;
  }
  if(S.nal < 64){ S.al[S.nal].alias = xs(alb); S.al[S.nal].m = m; S.nal++; }
  T->cur = sc; Val d; d.t = T_DICT; d.u.p = m->sc->v; dset(sc->v, alb, vref(d));
}

/* ---------------------------------------------------------------- consola, memoria, disco, host, pantalla */
static const struct { const char *n; Col c; } NAMED[] = {{"white",{255,255,255}},{"black",{0,0,0}},{"red",{255,0,0}},{"green",{0,255,0}},{"blue",{0,0,255}},{"yellow",{255,255,0}},{"cyan",{0,255,255}},{"magenta",{255,0,255}},{"gray",{128,128,128}},{"orange",{255,165,0}},{NULL,{0,0,0}}};
static double hue_v(double m1, double m2, double h){
  h = h - floor(h);
  if(h < 1.0 / 6) return m1 + (m2 - m1) * h * 6; if(h < 0.5) return m2;
  if(h < 2.0 / 3) return m1 + (m2 - m1) * (2.0 / 3 - h) * 6; return m1;
}
static Col cs_(SV *p, int from){
  Col c = {255, 255, 255}; int n = p->n - from; char **v = p->v + from;
  if(n > 0 && !strcasecmp(v[0], "hsl")){
    ll hh = n > 1 ? evi(v[1]) : 0; hh = ((hh % 360) + 360) % 360; double H = hh / 360.0, L = (n > 2 ? evi(v[2]) : 55) / 100.0, Sa = 0.9;
    double m2 = L <= 0.5 ? L * (1 + Sa) : L + Sa - L * Sa, m1 = 2 * L - m2;
    c.r = (unsigned char)(hue_v(m1, m2, H + 1.0 / 3) * 255); c.g = (unsigned char)(hue_v(m1, m2, H) * 255); c.b = (unsigned char)(hue_v(m1, m2, H - 1.0 / 3) * 255); return c;
  }
  if(n > 0 && !strcasecmp(v[0], "rgb")){ v++; n--; }
  if(n >= 3){ c.r = evi(v[0]) & 255; c.g = evi(v[1]) & 255; c.b = evi(v[2]) & 255; return c; }
  if(n > 0 && v[0][0] == '#' && strlen(v[0]) == 7){ unsigned r, g, b; if(sscanf(v[0] + 1, "%2x%2x%2x", &r, &g, &b) == 3){ c.r = r; c.g = g; c.b = b; } return c; }
  if(n > 0) for(int i = 0; NAMED[i].n; i++) if(!strcasecmp(NAMED[i].n, v[0])) return NAMED[i].c;
  return c;
}
static Col col_(Stmt *x){
  Col c = {255, 255, 255};
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "color")) return cs_(&x->o[i], 1);
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "write")){
    c.r = c.g = c.b = 0;
    for(int j = 1; j < x->o[i].n; j++){ char *eq = strchr(x->o[i].v[j], '='); if(!eq) continue; char k = toupper((unsigned char)x->o[i].v[j][0]); int v = (int)(evi(eq + 1) & 255); if(k == 'R') c.r = v; else if(k == 'G') c.g = v; else if(k == 'B') c.b = v; }
    return c;
  }
  return c;
}
static const char *cstr(const char *tx, Col *rgb, Buf *b){
  int hf = rgb ? 1 : S.hasfg, hb = S.hasbg; Col f = rgb ? *rgb : S.fg;
  if(!S.ansi || (!hf && !hb)){ bs(b, tx); return b->s; }
  char t[64]; if(hf){ snprintf(t, sizeof t, "\x1b[38;2;%d;%d;%dm", f.r, f.g, f.b); bs(b, t); }
  if(hb){ snprintf(t, sizeof t, "\x1b[48;2;%d;%d;%dm", S.bg.r, S.bg.g, S.bg.b); bs(b, t); }
  bs(b, tx); bs(b, "\x1b[0m"); return b->s;
}
static void do_console(Stmt *x, Scope *sc){
  const char *w = hw_(x, 1); Col rgb; int hr = 0;
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "color")){ rgb = cs_(&x->o[i], 1); hr = 1; break; }
  const char *tq = NULL; for(int i = 0; i < x->q.n; i++) if(!strncasecmp(x->q.v[i], "text;", 5)){ tq = x->q.v[i]; break; }
  char *tx = tq ? fm(tq + 5) : xs(""); Buf b = {0};
  if(!strcasecmp(w, "init")){
    if(hr){ S.fg = rgb; S.hasfg = 1; }
    for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "bg")){ S.bg = cs_(&x->o[i], 1); S.hasbg = 1; break; }
    outn(esc("\x1b[2J\x1b[H"));
  } else if(!strcasecmp(w, "clear")) outn(esc("\x1b[2J\x1b[H"));
  else if(!strcasecmp(w, "refresh")){}
  else if(!strcasecmp(w, "at")){ const char *r = og(x, "row"), *c = og(x, "col"); char t[64]; snprintf(t, sizeof t, "\x1b[%lld;%lldH", (r ? evi(r) : 0) + 1, (c ? evi(c) : 0) + 1); outn(esc(t)); }
  else if(!strcasecmp(w, "print")){ cstr(tx, hr ? &rgb : NULL, &b); out(b.s ? b.s : ""); }
  else if(!strcasecmp(w, "put")){ cstr(tx, hr ? &rgb : NULL, &b); outn(b.s ? b.s : ""); }
  else if(!strcasecmp(w, "beep")) outn("\a");
  else if(!strcasecmp(w, "read")){
    const char *n = og(x, "into"); if(!n || !shas(sc, n)) lerr("Undeclared variable: %s", n ? n : "(null)");
    const char *pm = og(x, "prompt"); if(pm && *pm){ char *p = fm(pm); Buf pb = {0}; bs(&pb, p); bc(&pb, ' '); Buf o2 = {0}; cstr(pb.s, hr ? &rgb : NULL, &o2); outn(o2.s); free(p); }
    char *r = readline_nogil(); if(!r) lerr("End of input (EOF)");
    Val cur = sget(sc, n); int numeric = (sty(sc, n) >= 0 && sty(sc, n) != 6) || isnumv(cur); vdrop(cur);
    double nv = 0; if(numeric){ char *e; nv = strpbrk(r, ".eE") ? strtod(r, &e) : (double)strtoll(r, &e, 10); if(*e) nv = 0; }
    ssetv(sc, n, numeric ? Vn(nv) : Vs(r)); free(r);
  } else lerr("Console: unknown operation: %s", w);
  free(tx);
}
static void do_mem(Stmt *x){
  const char *w = hw_(x, 1); const char *as = og(x, "addr"); ll a = as ? evi(as) : 0;
  const char *ts = og(x, "type"); char *ty = lowerdup(ts ? ts : ""); const char *vs_ = og(x, "value");
  const char *szs = og(x, "size");
  if(!strcasecmp(w, "write") && *ty){
    int f32 = !strcmp(ty, "f32"), f64 = !strcmp(ty, "f64"); if(!f32 && !f64) lerr("Mem: Type must be f32 or f64");
    double v = vs_ ? evd(vs_) : 0; int n = f32 ? 4 : 8; mc(a); mc(a + n - 1);
    if(f32){ float f = (float)v; memcpy(S.MEM + a, &f, 4); } else memcpy(S.MEM + a, &v, 8);
  } else if(!strcasecmp(w, "read") && *ty){
    int f32 = !strcmp(ty, "f32"), f64 = !strcmp(ty, "f64"); if(!f32 && !f64) lerr("Mem: Type must be f32 or f64");
    int n = f32 ? 4 : 8; mc(a); mc(a + n - 1); double v; if(f32){ float f; memcpy(&f, S.MEM + a, 4); v = f; } else memcpy(&v, S.MEM + a, 8);
    into(x, Vn(v));
  } else if(!strcasecmp(w, "write")){
    ll v = vs_ ? dint(evd(vs_)) : 0, sz = szs ? evi(szs) : 1;
    for(ll i = 0; i < sz; i++){ mc(a + i); S.MEM[a + i] = i < 8 ? (v >> (8 * i)) & 255 : (v < 0 ? 255 : 0); }
  } else if(!strcasecmp(w, "read")){
    ll sz = szs ? evi(szs) : 1; ull v = 0;
    for(ll i = sz - 1; i >= 0; i--){ mc(a + i); v = v * 256 + S.MEM[a + i]; }
    into(x, Vn((double)v));
  } else if(!strcasecmp(w, "fill")){
    const char *ls = og(x, "len"); ll n = ls ? evi(ls) : 0, v = vs_ ? dint(evd(vs_)) : 0; mc(a); mc(a + n - 1);
    for(ll i = 0; i < n; i++) S.MEM[a + i] = v & 255;
  } else if(!strcasecmp(w, "copy")){
    const char *fs = og(x, "from"), *tos = og(x, "to"), *ls = og(x, "len"); ll f = fs ? evi(fs) : 0, t = tos ? evi(tos) : 0, n = ls ? evi(ls) : 0;
    mc(f); mc(f + n - 1); mc(t); mc(t + n - 1); memmove(S.MEM + t, S.MEM + f, n);
  } else if(!strcasecmp(w, "writetext")){
    Val v = valof(x); char *tx = jstr(v); vdrop(v); size_t n = strlen(tx);
    for(size_t i = 0; i <= n; i++){ mc(a + (ll)i); S.MEM[a + i] = i < n ? (unsigned char)tx[i] : 0; } free(tx);
  } else if(!strcasecmp(w, "load")){      /* archivo real -> RAM emulada */
    const char *f = og(x, "file"); if(!f) lerr("Mem:Load needs File"); char *fe = fm(f), *p = fpath(fe, "Mem:Load");
    size_t n; char *d = readfile(p, &n); if(!d) lerr("Mem:Load: could not read %s", fe);
    const char *ls = og(x, "len"); if(ls) { ll m = evi(ls); if((ll)n > m) n = m; }
    if(n){ mc(a); mc(a + (ll)n - 1); memcpy(S.MEM + a, d, n); } free(d); free(p); free(fe);
  } else if(!strcasecmp(w, "dump")){      /* RAM emulada -> archivo real */
    const char *f = og(x, "file"), *ls = og(x, "len"); if(!f) lerr("Mem:Dump needs File"); ll n = ls ? evi(ls) : 0; mc(a); if(n > 0) mc(a + n - 1);
    char *fe = fm(f), *p = fpath(fe, "Mem:Dump"); if(writefile(p, (char *)S.MEM + a, n > 0 ? n : 0, "wb")) lerr("Mem:Dump: could not write %s", fe); free(p); free(fe);
  } else if(!strcasecmp(w, "find")){          /* Mem:Find Addr;a Len;n Text;"abc" (or Value;byte) Into;v -> address or -1 */
    Val pv = valof(x); char *pat; size_t pl;
    if(pv.t == T_NUM || pv.t == T_BOOL){ pat = xm(1); pat[0] = (char)((ll)dint(pv.u.n) & 255); pl = 1; } else { pat = jstr(pv); pl = strlen(pat); }
    vdrop(pv); const char *fl_ = og(x, "len"); ll n = fl_ ? evi(fl_) : (ll)S.memsz - a; if(n > (ll)S.memsz - a) n = (ll)S.memsz - a; mc(a); ll res = -1;
    if(pl) for(ll i = 0; i + (ll)pl <= n; i++) if(!memcmp(S.MEM + a + i, pat, pl)){ res = a + i; break; }
    free(pat); into(x, Vn((double)res));
  } else if(!strcasecmp(w, "cmp")){           /* Mem:Cmp A;x B;y Len;n Into;v -> -1, 0, 1 */
    const char *as2 = og(x, "a"), *bs2 = og(x, "b"), *ls = og(x, "len"); ll pa = as2 ? evi(as2) : 0, pb = bs2 ? evi(bs2) : 0, n = ls ? evi(ls) : 0;
    if(n > 0){ mc(pa); mc(pa + n - 1); mc(pb); mc(pb + n - 1); }
    int r = n > 0 ? memcmp(S.MEM + pa, S.MEM + pb, (size_t)n) : 0; into(x, Vn(r < 0 ? -1 : r > 0 ? 1 : 0));
  } else if(!strcasecmp(w, "hash")){          /* Mem:Hash Addr;a Len;n Into;v -> CRC-32 */
    const char *ls = og(x, "len"); ll n = ls ? evi(ls) : 0; if(n > 0){ mc(a); mc(a + n - 1); }
    into(x, Vn((double)crc32u(0, S.MEM + a, n > 0 ? (size_t)n : 0)));
  } else if(!strcasecmp(w, "swap")){          /* Mem:Swap From;a To;b Len;n */
    const char *fs = og(x, "from"), *tos = og(x, "to"), *ls = og(x, "len"); ll f = fs ? evi(fs) : 0, t = tos ? evi(tos) : 0, n = ls ? evi(ls) : 0;
    if(n > 0){ mc(f); mc(f + n - 1); mc(t); mc(t + n - 1); if(f < t + n && t < f + n) lerr("Mem:Swap: the blocks overlap");
      for(ll i = 0; i < n; i++){ unsigned char c = S.MEM[f + i]; S.MEM[f + i] = S.MEM[t + i]; S.MEM[t + i] = c; } }
  } else if(!strcasecmp(w, "readtext")){      /* Mem:ReadText Addr;a [Len;max] Into;v -> text up to the first 0 byte */
    const char *ls = og(x, "len"); ll mx = ls ? evi(ls) : (ll)S.memsz - a; if(mx > (ll)S.memsz - a) mx = (ll)S.memsz - a; mc(a); ll n = 0;
    while(n < mx && S.MEM[a + n]) n++;
    into(x, Vsn((const char *)S.MEM + a, (int)n));
  } else if(!strcasecmp(w, "setbit") || !strcasecmp(w, "clearbit") || !strcasecmp(w, "togglebit") || !strcasecmp(w, "testbit")){
    const char *bi = og(x, "bit"); ll bit = bi ? evi(bi) : 0; ll ba = a + (bit >> 3); int m = 1 << (bit & 7); mc(ba);
    if(!strcasecmp(w, "setbit")) S.MEM[ba] |= m; else if(!strcasecmp(w, "clearbit")) S.MEM[ba] &= ~m;
    else if(!strcasecmp(w, "togglebit")) S.MEM[ba] ^= m; else into(x, Vn((S.MEM[ba] & m) ? 1 : 0));
  } else if(!strcasecmp(w, "xor") || !strcasecmp(w, "and") || !strcasecmp(w, "or") || !strcasecmp(w, "not")){
    const char *ls = og(x, "len"); ll n = ls ? evi(ls) : 0, v = vs_ ? dint(evd(vs_)) : 0; if(n > 0){ mc(a); mc(a + n - 1); }
    for(ll i = 0; i < n; i++){ unsigned char *b = S.MEM + a + i; if(!strcasecmp(w, "xor")) *b ^= (unsigned char)v; else if(!strcasecmp(w, "and")) *b &= (unsigned char)v; else if(!strcasecmp(w, "or")) *b |= (unsigned char)v; else *b = (unsigned char)~*b; }
  } else lerr("Mem: use Write, Read, Fill, Copy, WriteText, Load, Dump, Find, Cmp, Hash, Swap, ReadText, SetBit, ClearBit, ToggleBit, TestBit, Xor, And, Or or Not");
  free(ty);
}
static void do_disk(Stmt *x){
  const char *w = hw_(x, 1); const char *fo = og(x, "file"); char *f = fm(fo ? fo : ""); Dict *VD = DP(S.vd);
  if(!strcasecmp(w, "list")){
    const char *po = og(x, "prefix"); char *pre = fm(po ? po : ""); Val l = Vl();
    for(int i = 0; i < VD->n; i++) if(!strncmp(VD->k[i], pre, strlen(pre))) lpush(LP(l), Vs(VD->k[i]));
    SI *t2 = xm(LP(l)->n * sizeof(SI) + 1); for(int i = 0; i < LP(l)->n; i++){ t2[i].v = LP(l)->a[i]; t2[i].i = i; } qsort(t2, LP(l)->n, sizeof(SI), sicmp);
    for(int i = 0; i < LP(l)->n; i++) LP(l)->a[i] = t2[i].v; free(t2); free(pre); into(x, l);
  } else if(!strcasecmp(w, "read")){ Val *p = dget(VD, f); if(!p) lerr("Disk: not found: %s", f); into(x, vref(*p)); }
  else if(!strcasecmp(w, "exists")) into(x, Vn(dget(VD, f) ? 1 : 0));
  else if(!strcasecmp(w, "size")){ Val *p = dget(VD, f); into(x, Vn(p ? SP(*p)->len : -1)); }
  else if(!strcasecmp(w, "usage")){ double s = 0; for(int i = 0; i < VD->n; i++) s += SP(VD->v[i])->len; into(x, Vn(s)); }
  else if(!strcasecmp(w, "write") || !strcasecmp(w, "append")){
    if(!*f) lerr("Disk: missing File"); Val v = valof(x); char *t = jstrdup_nl(v); vdrop(v);
    Val *p = dget(VD, f); Buf b = {0}; if(p && !strcasecmp(w, "append")) bs(&b, CSTR(*p)); bs(&b, t);
    char *r = btake(&b); dset(VD, f, Vs(r)); free(r); free(t); vdsave();
  } else if(!strcasecmp(w, "delete")){ dremove(VD, f); vdsave(); }
  else if(!strcasecmp(w, "rename") || !strcasecmp(w, "copy")){
    const char *to = og(x, "to"); char *t = fm(to ? to : ""); if(!*t) lerr("Disk: missing To");
    Val *p = dget(VD, f); if(!p) lerr("Disk: not found: %s", f); dset(VD, t, vref(*p)); if(!strcasecmp(w, "rename")) dremove(VD, f); free(t); vdsave();
  } else if(!strcasecmp(w, "format")){ while(VD->n) dremove(VD, VD->k[0]); vdsave(); }
  else lerr("Disk: use List, Read, Exists, Size, Usage, Write, Append, Delete, Rename, Copy or Format");
  free(f);
}
/*OS-BEGIN*/
/* ================================================================ v2.3 Os: operating-system layer (processes with pipes, mount, power, network, hostname ...)
 * Needs --allow-os (implied by --allow-all and --init). POSIX only; the system calls (Mount, Reboot, Ip ...) are Linux only. */
static int opt_int(Stmt *x, const char *k, int d);
static void repl(const char *lang);
#ifdef _WIN32
static int os_kiosk(void){ return 0; }
#endif
#ifndef _WIN32
#include <poll.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#ifdef __linux__
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/sysinfo.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/sysmacros.h>
#endif
extern char **environ;
typedef struct { char *id; pid_t pid; int in, out, err, done, code, sig; } OP;
static OP OPT[64]; static int OSN; static pthread_mutex_t OPM = PTHREAD_MUTEX_INITIALIZER; static int os_initmode;
static volatile sig_atomic_t os_pw;   /* 1 reboot, 2 halt, 3 poweroff: asked with a signal (Ctrl+Alt+Del, SIGUSR1/2); done by the reaper thread */
static void os_pw_sig(int sg){ os_pw = sg == SIGUSR1 ? 2 : sg == SIGUSR2 ? 3 : 1; }
static int os_kiosk(void){ return os_initmode; }
static void os_perm(const char *who){ need_perm(S.allow_os, who, "--allow-os"); }
static char **os_split(const char *s, int *n){   /* shell-like split: spaces, "double" and 'single' quotes, backslash */
  char **v = NULL; int c = 0, cap = 0; const char *p = s;
  for(;;){
    while(*p == ' ' || *p == '\t' || *p == '\n') p++;
    if(!*p) break;
    Buf b = {0}; int q = 0;
    while(*p && (q || (*p != ' ' && *p != '\t' && *p != '\n'))){
      if(q){ if(*p == q) q = 0; else if(*p == '\\' && q == '"' && p[1]){ bc(&b, *++p); } else bc(&b, *p); }
      else if(*p == '"' || *p == '\'') q = *p;
      else if(*p == '\\' && p[1]) bc(&b, *++p);
      else bc(&b, *p);
      p++;
    }
    if(c + 2 > cap){ cap = cap ? cap * 2 : 8; v = xr(v, (size_t)cap * sizeof *v); }
    v[c++] = btake(&b);
  }
  if(!v) v = xm(sizeof *v); v[c] = NULL; *n = c; return v;
}
static void os_free_argv(char **v){ if(v){ for(int i = 0; v[i]; i++) free(v[i]); free(v); } }
static int os_find(const char *id){ for(int i = 0; i < OSN; i++) if(OPT[i].id && !strcmp(OPT[i].id, id)) return i; return -1; }
/* collects pid status: from the reaper (init) or with waitpid; returns 1 when the process has finished */
static int os_poll_done(OP *o){
  if(o->done) return 1;
  int st; pid_t r = waitpid(o->pid, &st, WNOHANG);
  if(r == o->pid){ o->done = 1; o->code = WIFEXITED(st) ? WEXITSTATUS(st) : -1; o->sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0; if(o->sig) o->code = 128 + o->sig; return 1; }
  if(r < 0 && errno == ECHILD && !o->done && !os_initmode){ o->done = 1; o->code = -1; }
  return o->done;
}
/* In init mode a thread reaps every child (adopted orphans too) and records the status of the ones we started. */
static void *os_reaper(void *a){
  (void)a;
  for(;;){
#ifdef __linux__
    if(os_pw){ int c = os_pw; fflush(stdout); sync(); reboot(c == 2 ? RB_HALT_SYSTEM : c == 3 ? RB_POWER_OFF : RB_AUTOBOOT); os_pw = 0; }
#endif
    int st; pid_t p = waitpid(-1, &st, WNOHANG);
    if(p > 0){
      pthread_mutex_lock(&OPM);
      for(int i = 0; i < OSN; i++) if(OPT[i].id && OPT[i].pid == p && !OPT[i].done){ OPT[i].done = 1; OPT[i].code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0); OPT[i].sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0; }
      pthread_mutex_unlock(&OPM);
    } else usleep(p == 0 ? 50000 : 200000);
  }
  return NULL;
}
static void os_start_reaper(void){ pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, 256 << 10); pthread_create(&th, &at, os_reaper, NULL); }
static void os_setnb(int fd){ int f = fcntl(fd, F_GETFL); if(f >= 0) fcntl(fd, F_SETFL, f | O_NONBLOCK); }
/* starts the process; pipes: bit0 = stdin, bit1 = stdout, bit2 = stderr (separate), merge = stderr into stdout. Returns pid or -1 (error text in err) */
static pid_t os_launch(char **argv, char **envp, const char *dir, int pipes, int merge, int *fin, int *fout, int *ferr, char *err, size_t en){
  int pi[2] = {-1, -1}, po[2] = {-1, -1}, pe[2] = {-1, -1}, px[2];
  if((pipes & 1) && pipe(pi)) goto fail; if((pipes & 2) && pipe(po)) goto fail; if((pipes & 4) && !merge && pipe(pe)) goto fail; if(pipe(px)) goto fail;
  fcntl(px[1], F_SETFD, FD_CLOEXEC);
  fflush(stdout); fflush(stderr);
  pid_t pid = fork(); if(pid < 0) goto fail;
  if(pid == 0){
    setpgid(0, 0); signal(SIGPIPE, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGCHLD, SIG_DFL);
    if(pipes & 1){ dup2(pi[0], 0); } else if(pipes & 2 || pipes & 4){ int nul = open("/dev/null", O_RDONLY); if(nul >= 0){ dup2(nul, 0); close(nul); } }
    if(pipes & 2) dup2(po[1], 1); if(merge && (pipes & 2)) dup2(po[1], 2); else if(pipes & 4) dup2(pe[1], 2);
    for(int fd = 3; fd < 1024; fd++) if(fd != px[1]) close(fd);
    if(dir && *dir && chdir(dir)){ int e = errno; (void)!write(px[1], &e, sizeof e); _exit(127); }
    environ = envp; execvp(argv[0], argv); int e = errno; (void)!write(px[1], &e, sizeof e); _exit(127);
  }
  close(px[1]); if(pi[0] >= 0) close(pi[0]); if(po[1] >= 0) close(po[1]); if(pe[1] >= 0) close(pe[1]);
  { int e = 0; ssize_t r; do r = read(px[0], &e, sizeof e); while(r < 0 && errno == EINTR); close(px[0]);
    if(r == (ssize_t)sizeof e){ waitpid(pid, NULL, 0); snprintf(err, en, "%s: %s", argv[0], strerror(e)); if(pi[1] >= 0) close(pi[1]); if(po[0] >= 0) close(po[0]); if(pe[0] >= 0) close(pe[0]); return -1; } }
  *fin = pi[1]; *fout = po[0]; *ferr = pe[0]; if(*fin >= 0) fcntl(*fin, F_SETFD, FD_CLOEXEC); if(*fout >= 0) fcntl(*fout, F_SETFD, FD_CLOEXEC); if(*ferr >= 0) fcntl(*ferr, F_SETFD, FD_CLOEXEC); return pid;
fail: snprintf(err, en, "%s", strerror(errno)); return -1;
}
/* argv/env from the statement: Cmd;prog  Args;"a b 'c d'"  Arg;x (repeatable, exact)  Env;K=V (repeatable)  Shell;line (runs through /bin/sh -c) */
static char **os_argv(Stmt *x){
  char **av = NULL; int n = 0, cap = 0; const char *sh = og(x, "shell"), *cm = og(x, "cmd");
  #define OPUSH(s) do{ if(n + 2 > cap){ cap = cap ? cap * 2 : 8; av = xr(av, (size_t)cap * sizeof *av); } av[n++] = (s); av[n] = NULL; }while(0)
  if(sh){ OPUSH(xs("/bin/sh")); OPUSH(xs("-c")); OPUSH(fm(sh)); return av; }
  if(!cm) lerr("Os: missing Cmd (or Shell)");
  { char *c = fm(cm); int k; char **sp = os_split(c, &k); free(c); if(k == 0){ os_free_argv(sp); lerr("Os: empty Cmd"); } if(k > 1 && !og(x, "args")){ for(int i = 0; i < k; i++) OPUSH(sp[i]); free(sp); }   /* "Cmd;ls -l /" also works */
    else { OPUSH(sp[0]); for(int i = 1; i < k; i++) free(sp[i]); free(sp); } }
  { const char *a = og(x, "args"); if(a){ char *t = fm(a); int k; char **sp = os_split(t, &k); free(t); for(int i = 0; i < k; i++) OPUSH(sp[i]); free(sp); } }
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "arg")) OPUSH(fm(x->ov[i]));
  return av;
}
static char **os_envp(Stmt *x){
  int n = 0; for(char **e = environ; e && *e; e++) n++;
  int extra = 0; for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "env")) extra++;
  char **v = xm((size_t)(n + extra + 1) * sizeof *v); int c = 0; for(int i = 0; i < n; i++) v[c++] = xs(environ[i]);
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "env")){ char *kv = fm(x->ov[i]); char *eq = strchr(kv, '='); if(!eq){ free(kv); continue; } size_t kl = (size_t)(eq - kv);
    for(int j = 0; j < c; j++) if(!strncmp(v[j], kv, kl) && v[j][kl] == '='){ free(v[j]); v[j] = v[--c]; break; } v[c++] = kv; }
  v[c] = NULL; return v;
}
/* feeds stdin and collects stdout/stderr (the GIL must be released by the caller). returns 1 on timeout. */
static int os_pump(int *fin, int *fo, int *fe, const char *in, size_t inl, Buf *ob, Buf *eb, int tmo, pid_t pid){
  size_t sent = 0; double t0 = now(); int timedout = 0;
  if(*fin >= 0){ os_setnb(*fin); if(!inl){ close(*fin); *fin = -1; } }
  if(*fo >= 0) os_setnb(*fo); if(*fe >= 0) os_setnb(*fe);
  signal(SIGPIPE, SIG_IGN);
  while(*fin >= 0 || *fo >= 0 || *fe >= 0){
    struct pollfd p[3]; int n = 0, wi = -1, oi = -1, ei = -1;
    if(*fin >= 0){ wi = n; p[n].fd = *fin; p[n].events = POLLOUT; p[n++].revents = 0; }
    if(*fo >= 0){ oi = n; p[n].fd = *fo; p[n].events = POLLIN; p[n++].revents = 0; }
    if(*fe >= 0){ ei = n; p[n].fd = *fe; p[n].events = POLLIN; p[n++].revents = 0; }
    int w = 100; if(tmo >= 0){ double left = tmo - (now() - t0) * 1000; if(left <= 0){ timedout = 1; break; } if(left < w) w = (int)left + 1; }
    if(S.stop){ break; }
    int r = poll(p, (nfds_t)n, w); if(r < 0 && errno != EINTR) break;
    if(wi >= 0 && (p[wi].revents & (POLLOUT | POLLERR | POLLHUP))){ ssize_t k = write(*fin, in + sent, inl - sent); if(k > 0) sent += (size_t)k; if((k < 0 && errno != EAGAIN && errno != EINTR) || sent >= inl){ close(*fin); *fin = -1; } }
    char tmp[8192];
    if(oi >= 0 && (p[oi].revents & (POLLIN | POLLHUP | POLLERR))){ ssize_t k = read(*fo, tmp, sizeof tmp); if(k > 0){ for(ssize_t i = 0; i < k; i++) bc(ob, tmp[i]); } else if(k == 0 || (errno != EAGAIN && errno != EINTR)){ close(*fo); *fo = -1; } }
    if(ei >= 0 && (p[ei].revents & (POLLIN | POLLHUP | POLLERR))){ ssize_t k = read(*fe, tmp, sizeof tmp); if(k > 0){ for(ssize_t i = 0; i < k; i++) bc(eb, tmp[i]); } else if(k == 0 || (errno != EAGAIN && errno != EINTR)){ close(*fe); *fe = -1; } }
  }
  (void)pid; return timedout;
}
static int os_sigfrom(const char *s){
  if(!s || !*s) return SIGTERM; if(isdigit((unsigned char)*s)) return atoi(s); if(!strncasecmp(s, "sig", 3)) s += 3;
  static const struct { const char *n; int s; } T[] = { {"TERM", SIGTERM}, {"KILL", SIGKILL}, {"INT", SIGINT}, {"HUP", SIGHUP}, {"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"STOP", SIGSTOP}, {"CONT", SIGCONT}, {"QUIT", SIGQUIT}, {NULL, 0} };
  for(int i = 0; T[i].n; i++) if(!strcasecmp(s, T[i].n)) return T[i].s; lerr("Os:Kill: unknown signal: %s", s);
}
#ifdef __linux__
static unsigned long os_mflags(const char *o, char *data, size_t dn){
  unsigned long f = 0; data[0] = 0; char *t = xs(o), *sv = NULL;
  for(char *p = strtok_r(t, ",", &sv); p; p = strtok_r(NULL, ",", &sv)){
    if(!strcmp(p, "ro")) f |= MS_RDONLY; else if(!strcmp(p, "rw")) f &= ~(unsigned long)MS_RDONLY; else if(!strcmp(p, "nosuid")) f |= MS_NOSUID; else if(!strcmp(p, "nodev")) f |= MS_NODEV; else if(!strcmp(p, "noexec")) f |= MS_NOEXEC;
    else if(!strcmp(p, "sync")) f |= MS_SYNCHRONOUS; else if(!strcmp(p, "remount")) f |= MS_REMOUNT; else if(!strcmp(p, "bind")) f |= MS_BIND; else if(!strcmp(p, "noatime")) f |= MS_NOATIME; else if(!strcmp(p, "relatime")) f |= MS_RELATIME; else if(!strcmp(p, "rec")) f |= MS_REC;
    else { if(data[0]) strncat(data, ",", dn - strlen(data) - 1); strncat(data, p, dn - strlen(data) - 1); }
  }
  free(t); return f;
}
static void os_addr(struct sockaddr *sa, const char *ip, const char *who){ struct sockaddr_in *a = (struct sockaddr_in *)sa; memset(a, 0, sizeof *a); a->sin_family = AF_INET; if(inet_pton(AF_INET, ip, &a->sin_addr) != 1) lerr("%s: bad IPv4 address: %s", who, ip); }
static void os_power(int cmd, Stmt *x){
  if(getpid() != 1 && !(og(x, "force") && evi(og(x, "force")))) lerr("Os:%s: this program is not the system's init (PID 1), so this would shut down the whole computer. Add \"Force;1\" if you really want that", hw_(x, 1));
  fflush(stdout); fflush(stderr); sync();
  if(reboot(cmd) < 0) lerr("Os: the system refused (%s) - are you root / is this the real init?", strerror(errno));
}
#endif
static void do_os(Stmt *x){
  const char *w = hw_(x, 1); os_perm("Os");
  if(!strcasecmp(w, "run") || !strcasecmp(w, "spawn")){
    int spawn = !strcasecmp(w, "spawn"); char **av = os_argv(x), **ev_ = os_envp(x); const char *d = og(x, "dir"); char *dir = d ? fm(d) : NULL; const char *tmo_ = og(x, "timeout"); int tmo = tmo_ ? (int)evd(tmo_) : -1;
    int merge = og(x, "merge") && evi(og(x, "merge")); const char *ino = og(x, "in"); char *inp = ino ? fm(ino) : xs(""); const char *ido = og(x, "id"); char *id = ido ? fm(ido) : NULL;
    int fin, fo, fe; char er[300]; er[0] = 0;
    if(spawn){ if(!id || !*id){ os_free_argv(av); os_free_argv(ev_); free(dir); free(inp); free(id); lerr("Os:Spawn needs an Id"); } pthread_mutex_lock(&OPM); int dup = os_find(id) >= 0 && !OPT[os_find(id)].done; pthread_mutex_unlock(&OPM); if(dup){ os_free_argv(av); os_free_argv(ev_); free(dir); free(inp); lerr("Os:Spawn: the Id %s is already running", id); } }
    pid_t pid = os_launch(av, ev_, dir, spawn ? 7 : 7, merge, &fin, &fo, &fe, er, sizeof er);
    os_free_argv(av); os_free_argv(ev_); free(dir);
    if(pid < 0){ free(inp); free(id); lerr("Os:%s: %s", spawn ? "Spawn" : "Run", er); }
    if(spawn){
      pthread_mutex_lock(&OPM); int k = os_find(id); if(k >= 0){ OP *o = &OPT[k]; if(o->in >= 0) close(o->in); if(o->out >= 0) close(o->out); if(o->err >= 0) close(o->err); free(o->id); o->id = NULL; }
      k = -1; for(int i = 0; i < OSN; i++) if(!OPT[i].id){ k = i; break; } if(k < 0 && OSN < 64) k = OSN++;
      if(k < 0){ pthread_mutex_unlock(&OPM); kill(-pid, SIGKILL); free(inp); free(id); lerr("Os:Spawn: too many processes"); }
      OPT[k].id = id; OPT[k].pid = pid; OPT[k].in = fin; OPT[k].out = fo; OPT[k].err = fe; OPT[k].done = 0; OPT[k].code = 0; OPT[k].sig = 0; pthread_mutex_unlock(&OPM);
      os_setnb(fo); if(fe >= 0) os_setnb(fe);
      if(*inp){ (void)!write(fin, inp, strlen(inp)); } free(inp);
      into(x, Vn(pid)); return;
    }
    Buf ob = {0}, eb = {0}; pthread_mutex_unlock(&GIL); int to = os_pump(&fin, &fo, &fe, inp, strlen(inp), &ob, &eb, tmo, pid);
    if(to) kill(-pid, SIGKILL);
    int st = 0; { double t0 = now(); for(;;){ pid_t r = waitpid(pid, &st, WNOHANG); if(r == pid) break; if(r < 0 && errno != EINTR) break; if(!to && tmo >= 0 && (now() - t0) * 1000 > tmo + 2000){ kill(-pid, SIGKILL); to = 1; } usleep(2000); } }
    gil_lock(); if(fin >= 0) close(fin); if(fo >= 0) close(fo); if(fe >= 0) close(fe); free(inp); free(id);
    Val r = Vd(); Dict *D = DP(r); int code = WIFEXITED(st) ? WEXITSTATUS(st) : (WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1);
    dset(D, "code", Vn(code)); { char *s = btake(&ob); dset(D, "out", Vs(s)); free(s); } { char *s = btake(&eb); dset(D, "err", Vs(s)); free(s); } dset(D, "pid", Vn(pid)); dset(D, "timeout", Vb(to)); dset(D, "ok", Vb(code == 0 && !to));
    into(x, r); return;
  }
  if(!strcasecmp(w, "write") || !strcasecmp(w, "read") || !strcasecmp(w, "wait") || !strcasecmp(w, "kill") || !strcasecmp(w, "alive") || !strcasecmp(w, "close") || !strcasecmp(w, "forget")){
    const char *io = og(x, "id"); if(!io) lerr("Os:%s needs an Id", w); char *id = fm(io); pthread_mutex_lock(&OPM); int k = os_find(id); pthread_mutex_unlock(&OPM); if(k < 0){ char t[200]; snprintf(t, sizeof t, "%s", id); free(id); lerr("Os:%s: there is no process with Id %s", w, t); } free(id);
    OP *o = &OPT[k];
    if(!strcasecmp(w, "write")){
      const char *to = og(x, "text"); char *t = fm(to ? to : ""); const char *nl = og(x, "nl"); size_t n = strlen(t), off = 0; if(o->in < 0){ free(t); lerr("Os:Write: stdin of the process is closed"); }
      Buf b = {0}; for(size_t i = 0; i < n; i++) bc(&b, t[i]); if(nl && evi(nl)) bc(&b, '\n'); free(t); char *s = btake(&b); n = strlen(s);
      pthread_mutex_unlock(&GIL); signal(SIGPIPE, SIG_IGN); int fl = fcntl(o->in, F_GETFL); fcntl(o->in, F_SETFL, fl & ~O_NONBLOCK);
      while(off < n){ ssize_t r = write(o->in, s + off, n - off); if(r < 0){ if(errno == EINTR) continue; break; } off += (size_t)r; } gil_lock(); free(s);
      if(off < n) lerr("Os:Write: the process closed its input"); return;
    }
    if(!strcasecmp(w, "close")){ if(o->in >= 0){ close(o->in); o->in = -1; } return; }
    if(!strcasecmp(w, "read")){
      into_need(x); const char *st = og(x, "stream"); int fd = st && !strcasecmp(st, "err") ? o->err : o->out; int tmo = opt_int(x, "timeout", 0), mx = opt_int(x, "max", 65536); Buf b = {0};
      if(fd >= 0){
        pthread_mutex_unlock(&GIL); double t0 = now(); char tmp[8192];
        for(;;){
          struct pollfd p = { fd, POLLIN, 0 }; int left = tmo - (int)((now() - t0) * 1000); if(left < 0) left = 0; int r = poll(&p, 1, left > 100 ? 100 : left);
          if(r > 0){ ssize_t k = read(fd, tmp, sizeof tmp); if(k > 0){ for(ssize_t i = 0; i < k; i++) bc(&b, tmp[i]); if(b.n >= mx) break; tmo = 0; continue; } if(k == 0){ close(fd); if(fd == o->out) o->out = -1; else o->err = -1; break; } if(errno == EAGAIN || errno == EINTR) continue; break; }
          if(tmo <= 0 || (now() - t0) * 1000 >= tmo || S.stop) break;
        }
        gil_lock();
      }
      char *s = btake(&b); into(x, Vs(s)); free(s); return;
    }
    if(!strcasecmp(w, "alive")){ into_need(x); pthread_mutex_lock(&OPM); int d = os_poll_done(o); pthread_mutex_unlock(&OPM); into(x, Vb(!d)); return; }
    if(!strcasecmp(w, "kill")){ const char *sg = og(x, "sig"); char *s = sg ? fm(sg) : NULL; int sn = os_sigfrom(s); free(s); if(!o->done) kill(og(x, "group") && evi(og(x, "group")) ? -o->pid : o->pid, sn); return; }
    if(!strcasecmp(w, "forget")){ pthread_mutex_lock(&OPM); if(o->in >= 0) close(o->in); if(o->out >= 0) close(o->out); if(o->err >= 0) close(o->err); o->in = o->out = o->err = -1; free(o->id); o->id = NULL; pthread_mutex_unlock(&OPM); return; }
    /* wait */
    int tmo = opt_int(x, "timeout", -1); double t0 = now(); int d;
    pthread_mutex_unlock(&GIL); for(;;){ pthread_mutex_lock(&OPM); d = os_poll_done(o); pthread_mutex_unlock(&OPM); if(d || S.stop) break; if(tmo >= 0 && (now() - t0) * 1000 >= tmo) break; usleep(5000); } gil_lock();
    if(og(x, "into")) into(x, Vn(d ? o->code : -1)); return;
  }
  if(!strcasecmp(w, "list")){
    into_need(x); Val l = Vl(); pthread_mutex_lock(&OPM);
    for(int i = 0; i < OSN; i++) if(OPT[i].id){ Val r = Vd(); Dict *D = DP(r); int d = os_poll_done(&OPT[i]); dset(D, "id", Vs(OPT[i].id)); dset(D, "pid", Vn(OPT[i].pid)); dset(D, "alive", Vb(!d)); dset(D, "code", Vn(d ? OPT[i].code : -1)); lpush(LP(l), r); }
    pthread_mutex_unlock(&OPM); into(x, l); return;
  }
  if(!strcasecmp(w, "env")){
    const char *no = og(x, "name"); if(!no) lerr("Os:Env needs Name"); char *nm = fm(no); const char *vo = og(x, "value");
    if(vo){ char *v = fm(vo); setenv(nm, v, 1); free(v); } else { into_need(x); const char *g = getenv(nm); into(x, Vs(g ? g : "")); } free(nm); return;
  }
  if(!strcasecmp(w, "pid")){ into_need(x); into(x, Vn(getpid())); return; }
  if(!strcasecmp(w, "sync")){ sync(); return; }
  if(!strcasecmp(w, "uname")){ into_need(x); struct utsname u; if(uname(&u)) lerr("Os:Uname: %s", strerror(errno)); Val r = Vd(); Dict *D = DP(r); dset(D, "sys", Vs(u.sysname)); dset(D, "node", Vs(u.nodename)); dset(D, "release", Vs(u.release)); dset(D, "version", Vs(u.version)); dset(D, "machine", Vs(u.machine)); into(x, r); return; }
  if(!strcasecmp(w, "symlink") || !strcasecmp(w, "chmod") || !strcasecmp(w, "mknod")){
    const char *fo = og(x, "file"); if(!fo) lerr("Os:%s needs File", w); char *f = fm(fo);
    if(!strcasecmp(w, "symlink")){ const char *to = og(x, "to"); if(!to){ free(f); lerr("Os:Symlink needs To (what the link points to)"); } char *t = fm(to); int r = symlink(t, f); int e = errno; free(t); free(f); if(r) lerr("Os:Symlink: %s", strerror(e)); return; }
    if(!strcasecmp(w, "chmod")){ const char *mo = og(x, "mode"); if(!mo){ free(f); lerr("Os:Chmod needs Mode (e.g. 755, octal)"); } char *m = fm(mo); int r = chmod(f, (mode_t)strtol(m, NULL, 8)); int e = errno; free(m); free(f); if(r) lerr("Os:Chmod: %s", strerror(e)); return; }
    const char *ty = og(x, "type"); char *t = ty ? fm(ty) : xs("c"); mode_t md = !strcasecmp(t, "b") ? S_IFBLK : !strcasecmp(t, "p") ? S_IFIFO : S_IFCHR; free(t);
    #ifdef __linux__
    int r = mknod(f, md | 0666, md == S_IFIFO ? 0 : makedev((unsigned)opt_int(x, "major", 0), (unsigned)opt_int(x, "minor", 0)));
    #else
    int r = mknod(f, md | 0666, 0);
    #endif
    int e = errno; free(f); if(r) lerr("Os:Mknod: %s", strerror(e)); return;
  }
#ifdef __linux__
  if(!strcasecmp(w, "mount")){
    const char *so = og(x, "src"), *to = og(x, "target"), *ty = og(x, "type"), *oo = og(x, "opts"); if(!to) lerr("Os:Mount needs Target");
    char *src = so ? fm(so) : xs("none"), *tg = fm(to), *typ = ty ? fm(ty) : NULL, *op = oo ? fm(oo) : xs(""); char data[512]; unsigned long fl = os_mflags(op, data, sizeof data);
    if(og(x, "mkdir") && evi(og(x, "mkdir"))){ char *p = xs(tg); for(char *c = p + 1; *c; c++) if(*c == '/'){ *c = 0; mkdir(p, 0755); *c = '/'; } mkdir(p, 0755); free(p); }
    int r = mount(src, tg, typ, fl, data[0] ? data : NULL); int e = errno; free(src); free(op); char t[400]; snprintf(t, sizeof t, "%s on %s", typ ? typ : "?", tg); free(tg); free(typ);
    if(r) lerr("Os:Mount (%s): %s", t, strerror(e)); return;
  }
  if(!strcasecmp(w, "umount")){ const char *to = og(x, "target"); if(!to) lerr("Os:Umount needs Target"); char *tg = fm(to); int r = (og(x, "lazy") && evi(og(x, "lazy"))) ? umount2(tg, MNT_DETACH) : umount(tg); int e = errno; free(tg); if(r) lerr("Os:Umount: %s", strerror(e)); return; }
  if(!strcasecmp(w, "reboot")){ os_power(RB_AUTOBOOT, x); return; }
  if(!strcasecmp(w, "poweroff")){ os_power(RB_POWER_OFF, x); return; }
  if(!strcasecmp(w, "halt")){ os_power(RB_HALT_SYSTEM, x); return; }
  if(!strcasecmp(w, "hostname")){ const char *no = og(x, "name"); if(no){ char *n = fm(no); int r = sethostname(n, strlen(n)); int e = errno; free(n); if(r) lerr("Os:Hostname: %s", strerror(e)); } else { into_need(x); char h[256]; if(gethostname(h, sizeof h)) h[0] = 0; h[255] = 0; into(x, Vs(h)); } return; }
  if(!strcasecmp(w, "time")){ const char *so = og(x, "set"); if(!so) lerr("Os:Time: use Set;unix_seconds"); struct timeval tv; tv.tv_sec = (time_t)evd(so); tv.tv_usec = 0; if(settimeofday(&tv, NULL)) lerr("Os:Time: %s", strerror(errno)); return; }
  if(!strcasecmp(w, "info")){
    into_need(x); struct sysinfo si; if(sysinfo(&si)) lerr("Os:Info: %s", strerror(errno)); Val r = Vd(); Dict *D = DP(r); double u = si.mem_unit ? si.mem_unit : 1;
    dset(D, "uptime", Vn((double)si.uptime)); dset(D, "ram_total", Vn((double)si.totalram * u)); dset(D, "ram_free", Vn((double)si.freeram * u)); dset(D, "swap_total", Vn((double)si.totalswap * u)); dset(D, "procs", Vn(si.procs));
    dset(D, "load1", Vn(si.loads[0] / 65536.0)); dset(D, "load5", Vn(si.loads[1] / 65536.0)); dset(D, "load15", Vn(si.loads[2] / 65536.0)); dset(D, "init", Vb(os_initmode)); into(x, r); return;
  }
  if(!strcasecmp(w, "ip")){   /* Os:Ip("If;eth0";"Addr;10.0.2.15";"Mask;255.255.255.0";"Gw;10.0.2.2";"Dns;10.0.2.3") ; Os:Ip("If;lo";"Up;1") ; "Down;1" */
    const char *io = og(x, "if"); if(!io) lerr("Os:Ip needs If (interface, e.g. eth0 or lo)"); char *ifn = fm(io); struct ifreq ir; memset(&ir, 0, sizeof ir); snprintf(ir.ifr_name, IFNAMSIZ, "%s", ifn); free(ifn);
    int s = socket(AF_INET, SOCK_DGRAM, 0); if(s < 0) lerr("Os:Ip: %s", strerror(errno)); int bad = 0; char why[200]; why[0] = 0;
    const char *ao = og(x, "addr"), *mo = og(x, "mask"), *go = og(x, "gw"), *dn = og(x, "dns");
    if(ao){ char *a = fm(ao); struct sockaddr sa; os_addr(&sa, a, "Os:Ip"); free(a); memcpy(&ir.ifr_addr, &sa, sizeof sa); if(ioctl(s, SIOCSIFADDR, &ir)){ bad = 1; snprintf(why, sizeof why, "address: %s", strerror(errno)); } }
    if(!bad && mo){ char *m = fm(mo); struct sockaddr sa; os_addr(&sa, m, "Os:Ip"); free(m); memcpy(&ir.ifr_netmask, &sa, sizeof sa); if(ioctl(s, SIOCSIFNETMASK, &ir)){ bad = 1; snprintf(why, sizeof why, "mask: %s", strerror(errno)); } }
    int up = og(x, "up") && evi(og(x, "up")), down = og(x, "down") && evi(og(x, "down"));
    if(!bad && (up || ao || down)){ if(ioctl(s, SIOCGIFFLAGS, &ir)){ bad = 1; snprintf(why, sizeof why, "interface: %s", strerror(errno)); } else { if(down) ir.ifr_flags &= (short)~IFF_UP; else ir.ifr_flags |= IFF_UP | IFF_RUNNING; if(ioctl(s, SIOCSIFFLAGS, &ir)){ bad = 1; snprintf(why, sizeof why, "flags: %s", strerror(errno)); } } }
    if(!bad && go){ char *g = fm(go); struct rtentry rt; memset(&rt, 0, sizeof rt); os_addr(&rt.rt_gateway, g, "Os:Ip"); free(g); os_addr(&rt.rt_dst, "0.0.0.0", "Os:Ip"); os_addr(&rt.rt_genmask, "0.0.0.0", "Os:Ip"); rt.rt_flags = RTF_UP | RTF_GATEWAY; if(ioctl(s, SIOCADDRT, &rt) && errno != EEXIST){ bad = 1; snprintf(why, sizeof why, "route: %s", strerror(errno)); } }
    close(s); if(bad) lerr("Os:Ip: %s", why);
    if(dn){ char *d = fm(dn); mkdir("/etc", 0755); FILE *f = fopen("/etc/resolv.conf", "w"); if(f){ fprintf(f, "nameserver %s\n", d); fclose(f); } free(d); }
    return;
  }
#else
  if(!strcasecmp(w, "mount") || !strcasecmp(w, "umount") || !strcasecmp(w, "reboot") || !strcasecmp(w, "poweroff") || !strcasecmp(w, "halt") || !strcasecmp(w, "hostname") || !strcasecmp(w, "time") || !strcasecmp(w, "info") || !strcasecmp(w, "ip")) lerr("Os:%s is only available on Linux", w);
#endif
  lerr("Os: use Run, Spawn, Write, Read, Wait, Kill, Alive, Close, Forget, List, Env, Pid, Sync, Uname, Symlink, Chmod, Mknod, Mount, Umount, Reboot, Poweroff, Halt, Hostname, Time, Info or Ip");
}

/* ---- init mode: this process is the system's first process (PID 1) or is run with --init to try it out ---- */
#ifdef __linux__
static void os_mnt(const char *src, const char *tg, const char *ty, unsigned long fl, const char *data){ mkdir(tg, 0755); (void)mount(src, tg, ty, fl, data); }
static void os_cmdline(void){   /* kernel command line: logl.init=/path/program  logl.exit=poweroff|reboot|halt|repl */
  FILE *f = fopen("/proc/cmdline", "r"); if(!f) return; char b[4096]; size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0;
  char *sv = NULL; for(char *p = strtok_r(b, " \t\n", &sv); p; p = strtok_r(NULL, " \t\n", &sv)){ if(!strncmp(p, "logl.init=", 10)) setenv("LOGL_INIT_FILE", p + 10, 0); else if(!strncmp(p, "logl.exit=", 10)) setenv("LOGL_INIT_EXIT", p + 10, 0); }
}
#endif
static void os_init_setup(void){
  os_initmode = 1; S.allow_disk = S.allow_pins = S.allow_net = S.allowraw = S.allow_os = S.allow_ffi = 1; S.hw = 1;
#ifdef __linux__
  if(getpid() == 1){
    os_mnt("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL); os_mnt("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL); os_mnt("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
    os_mnt("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "gid=5,mode=620"); os_mnt("tmpfs", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777"); os_mnt("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755");
    if(fcntl(0, F_GETFD) < 0){ int fd = open("/dev/console", O_RDWR); if(fd >= 0){ dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if(fd > 2) close(fd); } }
    { char h[64] = ""; gethostname(h, sizeof h); if(!h[0] || !strcmp(h, "(none)")) (void)!sethostname("logos", 5); }
    setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 0); setenv("HOME", "/root", 0); setenv("TERM", "linux", 0);
    { int s = socket(AF_INET, SOCK_DGRAM, 0); if(s >= 0){ struct ifreq ir; memset(&ir, 0, sizeof ir); snprintf(ir.ifr_name, IFNAMSIZ, "lo"); struct sockaddr_in *a = (struct sockaddr_in *)&ir.ifr_addr; a->sin_family = AF_INET; a->sin_addr.s_addr = htonl(INADDR_LOOPBACK); ioctl(s, SIOCSIFADDR, &ir);
        if(!ioctl(s, SIOCGIFFLAGS, &ir)){ ir.ifr_flags |= IFF_UP | IFF_RUNNING; ioctl(s, SIOCSIFFLAGS, &ir); } close(s); } }
    os_cmdline();
  }
#endif
  os_start_reaper();
}
static void os_init_signals(void){ signal(SIGUSR1, os_pw_sig); signal(SIGUSR2, os_pw_sig); if(getpid() == 1) signal(SIGINT, os_pw_sig); }
static char *os_default_init(void){
  const char *e = getenv("LOGL_INIT_FILE"); static const char *L[] = { "/init.logall", "/init.log+", "/init.log-", "/etc/logos/init.logall", "/boot/init.logall", NULL };
  struct stat st; if(e && !stat(e, &st)) return xs(e); for(int i = 0; L[i]; i++) if(!stat(L[i], &st)) return xs(L[i]); return NULL;
}
static void os_init_after(int rc){   /* init must never return: the kernel would panic */
  fflush(stdout); fflush(stderr); const char *pol = getenv("LOGL_INIT_EXIT"); if(!pol || !*pol) pol = rc == 0 ? "poweroff" : "repl";
  fprintf(stderr, "\ninit: the program ended (code %d); action: %s\n", rc, pol);
  if(!strcmp(pol, "repl")){ fputs("init: recovery console (Log+). Os:Poweroff / Os:Reboot to leave.\n", stderr); S.stop = 0; S.gotint = 0; repl("log+"); }
#ifdef __linux__
  if(getpid() == 1){ sync(); reboot(!strcmp(pol, "reboot") ? RB_AUTOBOOT : !strcmp(pol, "halt") ? RB_HALT_SYSTEM : RB_POWER_OFF); for(;;) pause(); }
#endif
  fprintf(stderr, "init: (not PID 1: only simulating) it would '%s' now\n", pol); exit(rc);
}
#else
static void do_os(Stmt *x){ (void)x; lerr("Os: is not available on Windows yet"); }
#endif

/* ================================================================ v2.3 Lib: call C libraries (.so / .dylib) from Log. Needs --allow-ffi.
 *   Lib:Open("Path;libm.so.6";"Id;m")   (Path;self = the program itself and libc)     Lib:Close("Id;m")
 *   Lib:Call("Id;m";"Fn;pow";"Sig;dd>d";"Arg;2";"Arg;10";"Into;r")
 *   Sig = argument types, then '>' and the type of the result.  i = integer, d = double, s = text (char *), p = pointer (number), b = address in the emulated RAM (Mem)
 *   result: i int, l 64-bit integer, d double, s text, p pointer, v nothing.  Up to 6 integer/pointer arguments and 8 double arguments (x86-64 and ARM64).
 *   Lib:Str("Addr;p";"Into;t") reads a C string at a pointer; Lib:Copy("Addr;p";"To;ram_addr";"Len;n") copies bytes into the emulated RAM. A wrong call can crash the program. */
#ifndef _WIN32
#include <dlfcn.h>
static struct { char *id; void *h; } LIBS[32];
static void *lib_get(const char *id){ for(int i = 0; i < 32; i++) if(LIBS[i].id && !strcmp(LIBS[i].id, id)) return LIBS[i].h; return NULL; }
static void do_lib(Stmt *x){
  const char *w = hw_(x, 1); need_perm(S.allow_ffi, "Lib", "--allow-ffi");
#if !(defined(__x86_64__) || defined(__aarch64__))
  (void)w; lerr("Lib: calling C functions is only supported on x86-64 and ARM64 for now");
#else
  if(!strcasecmp(w, "open")){
    const char *po = og(x, "path"), *io = og(x, "id"); if(!po || !io) lerr("Lib:Open needs Path and Id"); char *p = fm(po), *id = fm(io);
    if(lib_get(id)){ free(p); free(id); lerr("Lib:Open: the Id is already open"); }
    void *h = dlopen(!strcasecmp(p, "self") ? NULL : p, RTLD_NOW | RTLD_LOCAL); if(!h){ const char *e = dlerror(); char t[400]; snprintf(t, sizeof t, "%s", e ? e : "unknown error"); free(p); free(id); lerr("Lib:Open: %s", t); }
    int k = -1; for(int i = 0; i < 32; i++) if(!LIBS[i].id){ k = i; break; } if(k < 0){ dlclose(h); free(p); free(id); lerr("Lib:Open: too many libraries"); }
    LIBS[k].id = id; LIBS[k].h = h; free(p); return;
  }
  if(!strcasecmp(w, "close")){ const char *io = og(x, "id"); if(!io) lerr("Lib:Close needs Id"); char *id = fm(io); for(int i = 0; i < 32; i++) if(LIBS[i].id && !strcmp(LIBS[i].id, id)){ dlclose(LIBS[i].h); free(LIBS[i].id); LIBS[i].id = NULL; } free(id); return; }
  if(!strcasecmp(w, "str")){
    into_need(x); const char *ao = og(x, "addr"); if(!ao) lerr("Lib:Str needs Addr"); uintptr_t a = (uintptr_t)(unsigned long long)evd(ao); if(!a){ into(x, Vs("")); return; }
    int mx = opt_int(x, "max", 65536); Buf b = {0}; for(int i = 0; i < mx && ((const char *)a)[i]; i++) bc(&b, ((const char *)a)[i]); char *s = btake(&b); into(x, Vs(s)); free(s); return;
  }
  if(!strcasecmp(w, "copy")){
    const char *ao = og(x, "addr"), *to = og(x, "to"), *lo = og(x, "len"); if(!ao || !to || !lo) lerr("Lib:Copy needs Addr, To and Len"); uintptr_t a = (uintptr_t)(unsigned long long)evd(ao); ll d = evi(to), n = evi(lo);
    if(d < 0 || n < 0 || (size_t)(d + n) > S.memsz) lerr("Lib:Copy: outside the emulated RAM"); if(n && !a) lerr("Lib:Copy: null pointer"); memcpy(S.MEM + d, (const void *)a, (size_t)n); return;
  }
  if(!strcasecmp(w, "sym")){ into_need(x); const char *io = og(x, "id"), *fo = og(x, "fn"); if(!io || !fo) lerr("Lib:Sym needs Id and Fn"); char *id = fm(io), *fn = fm(fo); void *h = lib_get(id); free(id); int ok = h && dlsym(h, fn); free(fn); into(x, Vb(ok)); return; }
  if(strcasecmp(w, "call")) lerr("Lib: use Open, Close, Call, Sym, Str or Copy");
  const char *io = og(x, "id"), *fo = og(x, "fn"), *so = og(x, "sig"); if(!io || !fo) lerr("Lib:Call needs Id and Fn"); char *id = fm(io), *fn = fm(fo); void *h = lib_get(id);
  if(!h){ char t[200]; snprintf(t, sizeof t, "%s", id); free(id); free(fn); lerr("Lib:Call: the library %s is not open", t); } free(id);
  void *fp = dlsym(h, fn); if(!fp){ char t[200]; snprintf(t, sizeof t, "%s", fn); free(fn); lerr("Lib:Call: the function %s does not exist in that library", t); } free(fn);
  char *sig = so ? fm(so) : xs(">l"); char *gt = strchr(sig, '>'); char ret = gt && gt[1] ? gt[1] : 'l'; int na = gt ? (int)(gt - sig) : (int)strlen(sig);
  long long iv[6] = {0}; double dv[8] = {0}; int ni = 0, nd = 0, ai = 0; char *keep[8]; int nk = 0;
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "arg")){
    if(ai >= na){ for(int k = 0; k < nk; k++) free(keep[k]); free(sig); lerr("Lib:Call: more Arg than types in Sig"); }
    char t = sig[ai++]; Val v = ev(x->ov[i]);
    if(t == 'd'){ if(nd >= 8){ vdrop(v); for(int k = 0; k < nk; k++) free(keep[k]); free(sig); lerr("Lib:Call: at most 8 double arguments"); } dv[nd++] = tonum(v); vdrop(v); }
    else { if(ni >= 6){ vdrop(v); for(int k = 0; k < nk; k++) free(keep[k]); free(sig); lerr("Lib:Call: at most 6 integer/pointer/text arguments"); }
      if(t == 's'){ char *c = jstr(v); vdrop(v); keep[nk++] = c; iv[ni++] = (long long)(intptr_t)c; }
      else if(t == 'b'){ double a = tonum(v); vdrop(v); if(a < 0 || (size_t)a >= S.memsz){ for(int k = 0; k < nk; k++) free(keep[k]); free(sig); lerr("Lib:Call: the RAM address is outside the emulated RAM"); } iv[ni++] = (long long)(intptr_t)(S.MEM + (size_t)a); }
      else if(t == 'i' || t == 'l' || t == 'p'){ double a = tonum(v); vdrop(v); iv[ni++] = t == 'p' ? (long long)(unsigned long long)a : (long long)a; }
      else { vdrop(v); for(int k = 0; k < nk; k++) free(keep[k]); free(sig); lerr("Lib:Call: unknown type in Sig: %c (use i, l, d, s, p, b)", t); } }
    if(nk >= 8 && ai < na) break;
  }
  if(ai < na){ for(int k = 0; k < nk; k++) free(keep[k]); free(sig); lerr("Lib:Call: Sig has %d argument(s) but only %d Arg given", na, ai); }
  free(sig);
  typedef long long (*FI)(long long, long long, long long, long long, long long, long long, double, double, double, double, double, double, double, double);
  typedef double (*FD)(long long, long long, long long, long long, long long, long long, double, double, double, double, double, double, double, double);
  Val res; fflush(stdout);
  if(ret == 'd'){ double r = ((FD)fp)(iv[0], iv[1], iv[2], iv[3], iv[4], iv[5], dv[0], dv[1], dv[2], dv[3], dv[4], dv[5], dv[6], dv[7]); res = Vn(r); }
  else { long long r = ((FI)fp)(iv[0], iv[1], iv[2], iv[3], iv[4], iv[5], dv[0], dv[1], dv[2], dv[3], dv[4], dv[5], dv[6], dv[7]);
    if(ret == 'v') res = Vn(0); else if(ret == 'i') res = Vn((double)(int)r); else if(ret == 's') res = Vs(r ? (const char *)(intptr_t)r : ""); else if(ret == 'l' || ret == 'p') res = Vn((double)r); else { for(int k = 0; k < nk; k++) free(keep[k]); lerr("Lib:Call: unknown result type: %c", ret); } }
  for(int k = 0; k < nk; k++) free(keep[k]);
  into(x, res);
#endif
}
#else
static void do_lib(Stmt *x){ (void)x; lerr("Lib: is not available on Windows yet"); }
#endif
/*OS-END*/

static void do_host(Stmt *x){
  const char *w = hw_(x, 1); const char *fo = og(x, "file"); char *f = fm(fo ? fo : ""); char *p = fpath(f, "Host");
  struct stat st; int ex_ = stat(p, &st) == 0;
  if(!strcasecmp(w, "list")){      /* Host:List [File;subfolder] [Mark;1: folders end in /] [Filter;.log+] [Hidden;1] */
    const char *base = *f ? p : S.root_dir; const char *mk = og(x, "mark"), *ft = og(x, "filter"), *hd = og(x, "hidden");
    int mark = mk && evi(mk), hidden = hd && evi(hd); char *flt = ft ? fm(ft) : NULL;
    DIR *d = opendir(base); Val l = Vl(); struct dirent *e;
    if(d){ while((e = readdir(d))){
      if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      if(!hidden && e->d_name[0] == '.') continue;
      char *fp = pjoin(base, e->d_name); struct stat s2; int isd = !stat(fp, &s2) && S_ISDIR(s2.st_mode); free(fp);
      if(flt && *flt && !isd){ size_t nl = strlen(e->d_name), fl = strlen(flt); if(nl < fl || strcasecmp(e->d_name + nl - fl, flt)) continue; }
      if(mark && isd){ char *nm = xm(strlen(e->d_name) + 2); sprintf(nm, "%s/", e->d_name); lpush(LP(l), Vs(nm)); free(nm); }
      else lpush(LP(l), Vs(e->d_name));
    } closedir(d); }
    free(flt);
    SI *t2 = xm(LP(l)->n * sizeof(SI) + 1); for(int i = 0; i < LP(l)->n; i++){ t2[i].v = LP(l)->a[i]; t2[i].i = i; } qsort(t2, LP(l)->n, sizeof(SI), sicmp);
    for(int i = 0; i < LP(l)->n; i++) LP(l)->a[i] = t2[i].v; free(t2); into(x, l);
  } else if(!strcasecmp(w, "read")){
    if(!ex_ || !S_ISREG(st.st_mode)) lerr("Host: not found: %s", f);
    size_t n; char *d = readfile(p, &n); if(!d) lerr("Host: could not read %s", f); Val v = Vsn(d, (int)n); free(d); into(x, v);
  } else if(!strcasecmp(w, "exists")) into(x, Vn(ex_));
  else if(!strcasecmp(w, "size")) into(x, Vn(ex_ ? (double)st.st_size : -1));
  else if(!strcasecmp(w, "write") || !strcasecmp(w, "append")){
    if(!*f) lerr("Host: missing File"); Val v = valof(x); const char *rw = og(x, "raw"); char *t = (rw && evi(rw)) ? jstr(v) : jstrdup_nl(v); vdrop(v);   /* Raw;1: keep a backslash-n as typed (needed to save source code) */
    int r = writefile(p, t, strlen(t), !strcasecmp(w, "append") ? "ab" : "wb"); free(t); if(r) lerr("Host: could not write %s: %s", f, strerror(errno));
  } else if(!strcasecmp(w, "delete")){ if(ex_ && S_ISREG(st.st_mode)) remove(p); }
  else if(!strcasecmp(w, "mkdir")){ if(mkdir(p, 0777) && errno != EEXIST) lerr("Host: mkdir failed: %s", strerror(errno)); }
  else if(!strcasecmp(w, "copy") || !strcasecmp(w, "move")){
    const char *to = og(x, "to"); if(!to) lerr("Host:%s needs To", w);
    if(!ex_ || !S_ISREG(st.st_mode)) lerr("Host: not found: %s", f);
    char *t = fm(to), *tp = fpath(t, "Host");
    if(!strcasecmp(w, "move")){
#ifdef _WIN32
      remove(tp);
#endif
      if(rename(p, tp)){ int en = errno; free(t); free(tp); lerr("Host:Move failed: %s", strerror(en)); }
    } else {
      size_t n; char *d = readfile(p, &n); if(!d){ free(t); free(tp); lerr("Host:Copy: could not read %s", f); }
      int r = writefile(tp, d, n, "wb"); free(d); if(r){ int en = errno; char tmp_[256]; snprintf(tmp_, sizeof tmp_, "%s", t); free(t); free(tp); lerr("Host:Copy: could not write %s: %s", tmp_, strerror(en)); }
    }
    free(t); free(tp);
  } else if(!strcasecmp(w, "lines")){      /* Host:Lines File;x Into;list -> list of lines (without the line ending) */
    if(!ex_ || !S_ISREG(st.st_mode)) lerr("Host: not found: %s", f);
    size_t n; char *d = readfile(p, &n); if(!d) lerr("Host: could not read %s", f);
    Val l = Vl(); size_t b = 0;
    for(size_t i = 0; i <= n; i++) if(i == n || d[i] == '\n'){
      if(i == n && b == n) break;
      size_t e2 = i; if(e2 > b && d[e2 - 1] == '\r') e2--; lpush(LP(l), Vsn(d + b, (int)(e2 - b))); b = i + 1;
    }
    free(d); into(x, l);
  } else if(!strcasecmp(w, "writelines")){  /* Host:WriteLines File;x Value;list */
    if(!*f) lerr("Host: missing File"); Val v = valof(x); if(v.t != T_LIST){ vdrop(v); lerr("Host:WriteLines needs a list"); }
    Buf b = {0}; for(int i = 0; i < LP(v)->n; i++){ char *s = jstr(LP(v)->a[i]); bs(&b, s); bc(&b, '\n'); free(s); }
    vdrop(v); int r = writefile(p, btake(&b), (size_t)b.n, "wb"); if(r) lerr("Host: could not write %s: %s", f, strerror(errno));
  } else if(!strcasecmp(w, "stat")){        /* Host:Stat File;x Into;dict -> exists, size, isdir, mtime */
    Val d = Vd(); dset(DP(d), "exists", Vn(ex_)); dset(DP(d), "size", Vn(ex_ ? (double)st.st_size : -1));
    dset(DP(d), "isdir", Vn(ex_ && S_ISDIR(st.st_mode))); dset(DP(d), "mtime", Vn(ex_ ? (double)st.st_mtime : 0)); into(x, d);
  } else if(!strcasecmp(w, "isdir")) into(x, Vn(ex_ && S_ISDIR(st.st_mode)));
  else if(!strcasecmp(w, "rmdir")){ if(ex_ && S_ISDIR(st.st_mode) && rmdir(p)) lerr("Host: rmdir failed (is the folder empty?): %s", strerror(errno)); }
  else if(!strcasecmp(w, "cwd")) into(x, Vs(S.root_dir));
  else if(!strcasecmp(w, "savejson")){      /* Host:SaveJson File;x.json Value;anything -> saves lists, dictionaries, texts and numbers */
    if(!*f) lerr("Host: missing File"); Val v = valof(x); Buf b = {0}; jdump(&b, v); vdrop(v);
    int r = writefile(p, btake(&b), (size_t)b.n, "wb"); if(r) lerr("Host: could not write %s: %s", f, strerror(errno));
  } else if(!strcasecmp(w, "loadjson")){    /* Host:LoadJson File;x.json Into;v */
    if(!ex_ || !S_ISREG(st.st_mode)) lerr("Host: not found: %s", f);
    char *tx = readfile(p, NULL); if(!tx) lerr("Host: could not read %s", f); int err = 0; Val v = jparse(tx, &err); free(tx);
    if(err){ vdrop(v); lerr("Host:LoadJson: %s is not valid JSON", f); } into(x, v);
  }
  else lerr("Host: use List, Read, Exists, Size, Write, Append, Delete, Mkdir, Copy, Move, Lines, WriteLines, Stat, IsDir, Rmdir, Cwd, SaveJson or LoadJson");
  free(f); free(p);
}

/* ======================================================================================================
 * v2.1: I2C, SPI and UART
 *   I2C:Write("Addr;0x27", "Byte;n" | "Bytes;1,2,3" | "Text;..", ["Bus;1"], ["Into;ack"])   ack = 1 if the device answered
 *   I2C:Read("Addr;0x48","Count;2",["Bus;1"],"Into;list")      error if the device does not answer
 *   I2C:Scan("Into;list",["Bus;1"])      I2C:Close
 *   SPI:Open("Bus;0","Cs;0",["Speed;1000000"],["Mode;0"])   SPI:Transfer(bytes.. ,"Into;list")   SPI:Write(bytes..)
 *   SPI:Read("Count;n","Into;list")   SPI:Close
 *   UART:Open("Port;/dev/ttyS0","Baud;115200",["Id;gps"])   UART:Write(["Id;gps"], bytes..)
 *   UART:Read(["Id;gps"],"Count;n",["Timeout;100"],["As;Text"],"Into;x")   UART:Close(["Id;gps"])
 * Without --hw they are VIRTUAL like the simulator: I2C has no devices (ack 0, empty scan), SPI and UART are loopbacks
 * (what you send comes back). With --hw --allow-pins they use the real /dev/i2c-N, /dev/spidevB.C and serial ports.
 * Real I2C/SPI: Linux only. Real UART: Linux and macOS. NOT TESTED ON REAL HARDWARE (UART was tested against a pty).
 * The kernel headers are not needed: the few ioctl numbers are written here (valid on x86, ARM, ARM64 and RISC-V).
 * ====================================================================================================== */
#ifndef _WIN32
#include <termios.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#endif
#define BUSMAX 4096

/* bytes from the options Byte; Bytes; Text; in the order written (same rules as the simulator) */
static int collect_bytes(Stmt *x, unsigned char *buf, int cap){
  int n = 0;
  for(int i = 0; i < x->no; i++){
    const char *k = x->o[i].v[0], *v = x->ov[i];
    if(!strcasecmp(k, "byte")){ if(n >= cap) lerr("Too many bytes (max %d)", cap); buf[n++] = (unsigned char)((long long)evd(v) & 255); }
    else if(!strcasecmp(k, "bytes")){
      Buf b = {0}; bc(&b, '['); bs(&b, v); bc(&b, ']'); char *e = btake(&b); Val l = ev(e); free(e);
      if(l.t != T_LIST){ vdrop(l); lerr("Bytes needs numbers separated by commas"); }
      for(int j = 0; j < LP(l)->n; j++){ if(n >= cap){ vdrop(l); lerr("Too many bytes (max %d)", cap); } buf[n++] = (unsigned char)((long long)numarg(LP(l)->a[j]) & 255); }
      vdrop(l);
    } else if(!strcasecmp(k, "text")){
      char *t = fm(v);
      for(char *p = t; *p; p++){
        int c = (unsigned char)*p;
        if(p[0] == '\\' && p[1]){ char q = p[1]; if(q == 'n') { c = '\n'; p++; } else if(q == 'r'){ c = '\r'; p++; } else if(q == 'f'){ c = '\f'; p++; } else if(q == 't'){ c = '\t'; p++; } else if(q == '0'){ c = 0; p++; } }
        if(n >= cap){ free(t); lerr("Too many bytes (max %d)", cap); }
        buf[n++] = (unsigned char)c;
      }
      free(t);
    }
  }
  return n;
}
static Val bytes_list(const unsigned char *b, int n){ Val l = Vl(); for(int i = 0; i < n; i++) lpush(LP(l), Vn(b[i])); return l; }
/* 1 = use the real device (needs --hw and --allow-pins), 0 = virtual */
static int bus_real(const char *who){ if(!S.hw) return 0; need_perm(S.allow_pins, who, "--allow-pins"); return 1; }
static int opt_int(Stmt *x, const char *k, int d){ const char *s = og(x, k); return s && *s ? (int)evd(s) : d; }

/* ---------------------------------------------------------------- I2C */
#ifdef __linux__
#define LG_I2C_SLAVE 0x0703
#define LG_I2C_SMBUS 0x0720
struct lg_smbus { unsigned char rw, cmd; unsigned int size; void *data; };   /* = struct i2c_smbus_ioctl_data */
static int i2c_fd[16] = {0}, i2c_have[16] = {0};
static int i2c_bus_fd(int bus){
  if(bus < 0 || bus > 15) lerr("I2C: Bus must be 0-15");
  if(!i2c_have[bus]){
    char path[64]; snprintf(path, sizeof path, "/dev/i2c-%d", bus);
    int fd = open(path, O_RDWR); if(fd < 0) lerr("I2C: could not open %s: %s (is I2C enabled, and are you root or in the i2c group?)", path, strerror(errno));
    i2c_fd[bus] = fd; i2c_have[bus] = 1;
  }
  return i2c_fd[bus];
}
static int i2c_probe(int fd, int addr){   /* same method as i2cdetect: read a byte in EEPROM ranges, "quick write" elsewhere */
  if(ioctl(fd, LG_I2C_SLAVE, addr) < 0) return 0;
  struct lg_smbus a; unsigned char d[34]; memset(&a, 0, sizeof a); memset(d, 0, sizeof d);
  if((addr >= 0x30 && addr <= 0x37) || (addr >= 0x50 && addr <= 0x5f)){ a.rw = 1; a.size = 1; a.data = d; }
  else { a.rw = 0; a.size = 0; a.data = NULL; }
  return ioctl(fd, LG_I2C_SMBUS, &a) >= 0;
}
#endif
static void do_i2c(Stmt *x){
  const char *w = hw_(x, 1); int real = bus_real("I2C"); int bus = opt_int(x, "bus", 1);
  if(!strcasecmp(w, "scan")){
    into_need(x); Val l = Vl();
#ifdef __linux__
    if(real){ int fd = i2c_bus_fd(bus); for(int a = 8; a < 120; a++) if(i2c_probe(fd, a)) lpush(LP(l), Vn(a)); }
#else
    if(real) lerr("I2C: real I2C is only available on Linux");
#endif
    into(x, l); return;
  }
  if(!strcasecmp(w, "close")){
#ifdef __linux__
    for(int b = 0; b < 16; b++) if(i2c_have[b]){ close(i2c_fd[b]); i2c_have[b] = 0; }
#endif
    return;
  }
  int isw = !strcasecmp(w, "write"), isr = !strcasecmp(w, "read");
  if(!isw && !isr) lerr("Unknown I2C operation: %s (valid: Write, Read, Scan, Close)", w);
  const char *ad = og(x, "addr"); if(!ad) lerr("I2C: Addr is missing");
  long long addr = (long long)evd(ad) & 127;
  if(isw){
    unsigned char buf[BUSMAX]; int n = collect_bytes(x, buf, BUSMAX); int ack = 0;
#ifdef __linux__
    if(real){ int fd = i2c_bus_fd(bus); if(n == 0) ack = i2c_probe(fd, (int)addr); else if(ioctl(fd, LG_I2C_SLAVE, (int)addr) >= 0) ack = write(fd, buf, n) == n; }
#else
    if(real) lerr("I2C: real I2C is only available on Linux");
#endif
    (void)n; if(og(x, "into")) into(x, Vn(ack)); return;
  }
  int cnt = opt_int(x, "count", 1); if(cnt < 1 || cnt > BUSMAX) lerr("I2C: Count must be 1-%d", BUSMAX);
  into_need(x);
#ifdef __linux__
  if(real){
    int fd = i2c_bus_fd(bus); unsigned char buf[BUSMAX];
    if(ioctl(fd, LG_I2C_SLAVE, (int)addr) < 0 || read(fd, buf, cnt) != cnt) lerr("I2C: no answer from address 0x%02X", (unsigned)addr);
    into(x, bytes_list(buf, cnt)); return;
  }
#else
  if(real) lerr("I2C: real I2C is only available on Linux");
#endif
  lerr("I2C: no answer from address 0x%02X", (unsigned)addr);   /* virtual bus: there are no devices */
}

/* ---------------------------------------------------------------- SPI */
static int spi_open_ = 0, spi_fd = -1, spi_speed = 1000000;
#ifdef __linux__
struct lg_spi_xfer { unsigned long long tx, rx; unsigned int len, speed; unsigned short delay; unsigned char bits, cs_change, tx_nbits, rx_nbits, word_delay, pad; };   /* = struct spi_ioc_transfer (32 bytes) */
typedef char lg_spi_size_check[sizeof(struct lg_spi_xfer) == 32 ? 1 : -1];
#define LG_SPI_MSG1      0x40206B00u   /* SPI_IOC_MESSAGE(1) */
#define LG_SPI_WR_MODE   0x40016B01u
#define LG_SPI_WR_BITS   0x40016B03u
#define LG_SPI_WR_SPEED  0x40046B04u
#endif
static void spi_xfer(const unsigned char *tx, unsigned char *rx, int n){
  if(!spi_open_) lerr("SPI: not open (use SPI:Open first)");
  if(spi_fd < 0){ memcpy(rx, tx, n); return; }   /* virtual: loopback (MISO wired to MOSI) */
#ifdef __linux__
  struct lg_spi_xfer t; memset(&t, 0, sizeof t);
  t.tx = (unsigned long long)(uintptr_t)tx; t.rx = (unsigned long long)(uintptr_t)rx; t.len = (unsigned)n; t.speed = (unsigned)spi_speed; t.bits = 8;
  if(ioctl(spi_fd, LG_SPI_MSG1, &t) < 0) lerr("SPI: transfer failed: %s", strerror(errno));
#endif
}
static void do_spi(Stmt *x){
  const char *w = hw_(x, 1);
  if(!strcasecmp(w, "open")){
    int real = bus_real("SPI"); if(spi_open_) lerr("SPI: already open (use SPI:Close first)");
    int bus = opt_int(x, "bus", 0), cs = opt_int(x, "cs", 0), mode = opt_int(x, "mode", 0), sp = opt_int(x, "speed", 1000000);
    if(mode < 0 || mode > 3) lerr("SPI: Mode must be 0-3");
    if(sp < 1) lerr("SPI: Speed must be positive");
    spi_speed = sp; spi_fd = -1;
    if(real){
#ifdef __linux__
      char path[64]; snprintf(path, sizeof path, "/dev/spidev%d.%d", bus, cs);
      int fd = open(path, O_RDWR); if(fd < 0) lerr("SPI: could not open %s: %s (is SPI enabled, and are you root or in the spi group?)", path, strerror(errno));
      unsigned char m = (unsigned char)mode, bits = 8; unsigned int spd = (unsigned)sp;
      if(ioctl(fd, LG_SPI_WR_MODE, &m) < 0 || ioctl(fd, LG_SPI_WR_BITS, &bits) < 0 || ioctl(fd, LG_SPI_WR_SPEED, &spd) < 0){ int e = errno; close(fd); lerr("SPI: could not configure %s: %s", path, strerror(e)); }
      spi_fd = fd;
#else
      (void)bus; (void)cs; lerr("SPI: real SPI is only available on Linux");
#endif
    }
    spi_open_ = 1; return;
  }
  if(!strcasecmp(w, "close")){
#ifndef _WIN32
    if(spi_fd >= 0) close(spi_fd);
#endif
    spi_fd = -1; spi_open_ = 0; return;
  }
  unsigned char tx[BUSMAX], rx[BUSMAX]; int n;
  if(!strcasecmp(w, "transfer") || !strcasecmp(w, "write")){
    n = collect_bytes(x, tx, BUSMAX); if(n == 0) lerr("SPI:%s needs Byte, Bytes or Text", w);
    spi_xfer(tx, rx, n);
    if(!strcasecmp(w, "transfer")){ into_need(x); into(x, bytes_list(rx, n)); }
    return;
  }
  if(!strcasecmp(w, "read")){
    n = opt_int(x, "count", 0); if(n < 1 || n > BUSMAX) lerr("SPI:Read needs Count between 1 and %d", BUSMAX);
    into_need(x); memset(tx, 0, (size_t)n); spi_xfer(tx, rx, n); into(x, bytes_list(rx, n)); return;
  }
  lerr("Unknown SPI operation: %s (valid: Open, Transfer, Write, Read, Close)", w);
}

/* ---------------------------------------------------------------- UART */
typedef struct { char id[32]; int used, fd; unsigned char q[BUSMAX]; int head, cnt; } Uart;
static Uart uarts[4];
static Uart *uart_find(const char *id, int create){
  for(int i = 0; i < 4; i++) if(uarts[i].used && !strcmp(uarts[i].id, id)) return &uarts[i];
  if(!create) return NULL;
  for(int i = 0; i < 4; i++) if(!uarts[i].used){ memset(&uarts[i], 0, sizeof uarts[i]); uarts[i].used = 1; uarts[i].fd = -1; snprintf(uarts[i].id, sizeof uarts[i].id, "%s", id); return &uarts[i]; }
  lerr("UART: at most 4 ports can be open at the same time");
}
#ifndef _WIN32
static speed_t uart_baud(int b){
  switch(b){
    case 1200: return B1200; case 2400: return B2400; case 4800: return B4800; case 9600: return B9600; case 19200: return B19200;
    case 38400: return B38400; case 57600: return B57600; case 115200: return B115200; case 230400: return B230400;
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
  }
  lerr("UART: unsupported Baud %d (valid: 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600)", b);
}
#endif
static char *uart_id(Stmt *x){ const char *s = og(x, "id"); return s ? fm(s) : xs("uart0"); }
static void do_uart(Stmt *x){
  const char *w = hw_(x, 1); char *id = uart_id(x);
  if(!strcasecmp(w, "open")){
    int real = bus_real("UART"); if(uart_find(id, 0)) lerr("UART: '%s' is already open", id);
    int baud = opt_int(x, "baud", 9600); Uart *u = uart_find(id, 1);
    if(real){
#ifndef _WIN32
      const char *po = og(x, "port"); if(!po){ u->used = 0; lerr("UART:Open needs Port (for example Port;/dev/ttyS0)"); }
      char *port = fm(po); speed_t sp;
      { Uart *keep = u; keep->used = 0; sp = uart_baud(baud); keep->used = 1; }
      int fd = open(port, O_RDWR | O_NOCTTY | O_NONBLOCK);
      if(fd < 0){ u->used = 0; char *m = xs(strerror(errno)); lerr("UART: could not open %s: %s", port, m); }
      struct termios t; if(tcgetattr(fd, &t) < 0){ close(fd); u->used = 0; lerr("UART: %s is not a serial port", port); }
      cfmakeraw(&t); cfsetispeed(&t, sp); cfsetospeed(&t, sp); t.c_cflag |= CLOCAL | CREAD; t.c_cc[VMIN] = 0; t.c_cc[VTIME] = 0;
      if(tcsetattr(fd, TCSANOW, &t) < 0){ close(fd); u->used = 0; lerr("UART: could not configure %s", port); }
      u->fd = fd; free(port);
#else
      u->used = 0; lerr("UART: real serial ports are not available on Windows yet");
#endif
    }
    return;
  }
  Uart *u = uart_find(id, 0); if(!u && strcasecmp(w, "close")) lerr("UART: '%s' is not open (use UART:Open first)", id);
  if(!strcasecmp(w, "close")){
    if(u){
#ifndef _WIN32
      if(u->fd >= 0) close(u->fd);
#endif
      u->used = 0; u->fd = -1;
    }
    return;
  }
  if(!strcasecmp(w, "write")){
    unsigned char buf[BUSMAX]; int n = collect_bytes(x, buf, BUSMAX);
    if(u->fd >= 0){
#ifndef _WIN32
      int off = 0; while(off < n){ ssize_t r = write(u->fd, buf + off, (size_t)(n - off)); if(r < 0){ if(errno == EAGAIN){ fd_set wf; FD_ZERO(&wf); FD_SET(u->fd, &wf); struct timeval tv = { 0, 100000 }; select(u->fd + 1, NULL, &wf, NULL, &tv); continue; } lerr("UART: write failed: %s", strerror(errno)); } off += (int)r; }
#endif
    } else {
      if(u->cnt + n > BUSMAX) lerr("UART: virtual buffer full (%d bytes)", BUSMAX);
      for(int i = 0; i < n; i++) u->q[(u->head + u->cnt++) % BUSMAX] = buf[i];
    }
    return;
  }
  if(!strcasecmp(w, "read")){
    int cnt = opt_int(x, "count", 0), tmo = opt_int(x, "timeout", 100); unsigned char buf[BUSMAX]; int got = 0;
    if(cnt < 1 || cnt > BUSMAX) lerr("UART:Read needs Count between 1 and %d", BUSMAX);
    into_need(x);
    if(u->fd >= 0){
#ifndef _WIN32
      struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
      while(got < cnt){
        struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
        long el = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000; long left = tmo - el; if(left < 0) left = 0;
        fd_set rf; FD_ZERO(&rf); FD_SET(u->fd, &rf); struct timeval tv = { left / 1000, (left % 1000) * 1000 };
        int pr = select(u->fd + 1, &rf, NULL, NULL, &tv);   /* select, not poll: poll() is unreliable with tty devices on macOS */
        if(pr > 0){ ssize_t r = read(u->fd, buf + got, (size_t)(cnt - got)); if(r > 0) got += (int)r; else if(r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) break; }
        else if(pr == 0) break;
      }
#endif
    } else {
      while(got < cnt && u->cnt > 0){ buf[got++] = u->q[u->head]; u->head = (u->head + 1) % BUSMAX; u->cnt--; }
    }
    const char *as = og(x, "as");
    if(as && !strcasecmp(as, "text")) into(x, Vsn((const char *)buf, got)); else into(x, bytes_list(buf, got));
    return;
  }
  lerr("Unknown UART operation: %s (valid: Open, Write, Read, Close)", w);
}

/* ======================================================================================================
 * v2.1: NETWORK  (needs --allow-net; the network is REAL, there is no virtual mode)
 *   Net:Tcp("Connect","Host;h","Port;80","Id;c",["Timeout;5000"])      Net:Tcp("Listen","Port;8080","Id;srv",["Bind;127.0.0.1"],["Into;port"])
 *   Net:Tcp("Accept","Id;srv","Into;cid",["Timeout;0"])   Net:Tcp("Send","Id;c", Byte/Bytes/Text..)   Net:Tcp("Recv","Id;c",["Count;n"],["Timeout;ms"],["As;Text"],"Into;x")
 *   Net:Tcp("Status","Id;c","Into;open")   Net:Tcp("Close","Id;c")
 *   Net:Udp("Open","Id;u",["Port;n"],["Into;port"])  Net:Udp("Send","Id;u","Host;h","Port;n",data..)  Net:Udp("Recv","Id;u",["Timeout;ms"],["As;Text"],"Into;x",["From;var"])  Net:Udp("Close","Id;u")
 *   Http:Get("Url;http://h:p/path","Into;body",["Status;var"],["Timeout;5000"],["Header;Name: value"])    Http:Post(same + "Text;body",["Type;application/json"])
 *   Net:Http("Listen","Port;8080",["Id;web"],["Bind;127.0.0.1"],["Into;port"])  +  On:Net("Request"){ ... Net:Respond("Status;200","Type;text/plain","Text;hi") }
 *   Events: On:Net("Request" | "Connection" | "Data" | "Udp" | "Closed"). The handler sees: net_id, net_data, net_from, req_method, req_path, req_query, req_body.
 * Listening sockets bind to 127.0.0.1 unless you write Bind;0.0.0.0 (then the whole network can reach them: mind your firewall).
 * Limits: https:// is NOT supported (no TLS in this build), HTTP redirects are not followed, requests are read with a 2 s timeout,
 *         request bodies up to 1 MB (Content-Length only, no chunked uploads), one Send up to 4096 bytes.
 * ====================================================================================================== */
#ifdef _WIN32
static void net_init(void){ static int ok; if(!ok){ WSADATA wd; if(WSAStartup(MAKEWORD(2, 2), &wd)) lerr("Net: could not start the network layer"); ok = 1; } }
static void set_nb(sock_t s, int nb){ u_long m = (u_long)nb; ioctlsocket(s, FIONBIO, &m); }
#define NET_WOULDBLOCK (WSAGetLastError() == WSAEWOULDBLOCK || WSAGetLastError() == WSAEINPROGRESS)
#else
static void net_init(void){}
static void set_nb(sock_t s, int nb){ int f = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, nb ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK)); }
#define NET_WOULDBLOCK (errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EAGAIN)
#endif
static void net_perm(const char *who){ need_perm(S.allow_net, who, "--allow-net"); net_init(); }
static int wait_fd(sock_t s, int wr, int ms){   /* >0 ready, 0 timeout */
  fd_set f; FD_ZERO(&f); FD_SET(s, &f); struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
  return select((int)s + 1, wr ? NULL : &f, wr ? &f : NULL, NULL, &tv);
}
static int net_sendall(sock_t s, const char *d, size_t n){
  while(n){ int k = (int)send(s, d, (int)n, 0); if(k <= 0) return -1; d += k; n -= (size_t)k; }
  return 0;
}
/* the GIL must be RELEASED by the caller while this blocks; it never calls lerr */
static sock_t net_connect(const char *host, int port, int tmo, char *err, size_t en){
  struct addrinfo hints, *res = NULL, *ai; memset(&hints, 0, sizeof hints); hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
  char ps[16]; snprintf(ps, sizeof ps, "%d", port);
  if(getaddrinfo(host, ps, &hints, &res) || !res){ snprintf(err, en, "could not resolve %s", host); return SOCK_BAD; }
  sock_t s = SOCK_BAD;
  for(ai = res; ai; ai = ai->ai_next){
    sock_t c = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol); if(c == SOCK_BAD) continue;
    set_nb(c, 1); int r = connect(c, ai->ai_addr, (int)ai->ai_addrlen);
    if(r != 0 && NET_WOULDBLOCK){
      if(wait_fd(c, 1, tmo) > 0){ int e = 0; socklen_t el = sizeof e; getsockopt(c, SOL_SOCKET, SO_ERROR, (char *)&e, &el); r = e ? -1 : 0; } else r = -1;
    }
    if(r == 0){ set_nb(c, 0); s = c; break; }
    sclose(c);
  }
  freeaddrinfo(res);
  if(s == SOCK_BAD) snprintf(err, en, "could not connect to %s:%d", host, port);
  return s;
}
static sock_t net_listen_sock(int type, const char *bind_, int port, int *outport, char *err, size_t en){
  sock_t s = socket(AF_INET, type, 0); if(s == SOCK_BAD){ snprintf(err, en, "could not create a socket"); return SOCK_BAD; }
#ifndef _WIN32
  { int o = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&o, sizeof o); }
#endif
  struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port);
  if(inet_pton(AF_INET, bind_, &a.sin_addr) != 1){ sclose(s); snprintf(err, en, "Bind must be an IPv4 address such as 127.0.0.1 or 0.0.0.0"); return SOCK_BAD; }
  if(bind(s, (struct sockaddr *)&a, sizeof a) || (type == SOCK_STREAM && listen(s, 16))){ sclose(s); snprintf(err, en, "could not listen on %s:%d (is the port in use?)", bind_, port); return SOCK_BAD; }
  socklen_t sl = sizeof a; getsockname(s, (struct sockaddr *)&a, &sl); *outport = ntohs(a.sin_port);
  return s;
}

/* ---- table of open sockets, shared with the polling thread ---- */
#define NETMAX 32
#define NETBIG (1 << 20)   /* largest message for Net:Tcp / Net:Ws / Mqtt:Publish Send calls */
enum { NS_FREE, NS_CONN, NS_LISTEN, NS_UDP, NS_HTTP, NS_RESP, NS_WS, NS_MQTT };
enum { NE_REQUEST, NE_CONNECTION, NE_DATA, NE_UDP, NE_CLOSED, NE_WSOPEN, NE_WSMSG, NE_WSCLOSE, NE_MESSAGE, NE_COUNT };
typedef struct { int kind, closed, npend, idx; char id[40]; sock_t s; char pend[16][40]; } NetS;
static NetS NSL[NETMAX];
static pthread_mutex_t NETM = PTHREAD_MUTEX_INITIALIZER;
static volatile int net_has[NE_COUNT];   /* handlers registered per event type */
static int net_seq, net_started;
static char cur_resp[40];                /* the request being answered by the running On:Net("Request") handler */

/* per-connection state of WebSocket / MQTT sockets (receive buffer, message being assembled, keepalive). Only touched with NETM held. */
typedef struct { unsigned char *b, *msg; int n, mlen, mop; double last_tx; int keepalive; } NetX;
static NetX NX[NETMAX];
static int ns_add(int kind, const char *id, sock_t s){   /* 0 ok, -1 table full, -2 id in use */
  int r = -1; pthread_mutex_lock(&NETM);
  for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !strcmp(NSL[i].id, id)){ r = -2; break; }
  if(r == -1) for(int i = 0; i < NETMAX; i++) if(!NSL[i].kind){ memset(&NSL[i], 0, sizeof NSL[i]); NSL[i].kind = kind; NSL[i].idx = i; snprintf(NSL[i].id, sizeof NSL[i].id, "%s", id); NSL[i].s = s; memset(&NX[i], 0, sizeof NX[i]); NX[i].last_tx = now(); r = 0; break; }
  pthread_mutex_unlock(&NETM); return r;
}
static int ns_get(const char *id, NetS *o){ int r = 0; pthread_mutex_lock(&NETM); for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !strcmp(NSL[i].id, id)){ *o = NSL[i]; r = 1; break; } pthread_mutex_unlock(&NETM); return r; }
static void ns_del(const char *id){ pthread_mutex_lock(&NETM); for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !strcmp(NSL[i].id, id)){ if(NSL[i].s != SOCK_BAD) sclose(NSL[i].s); NSL[i].kind = 0; free(NX[i].b); free(NX[i].msg); memset(&NX[i], 0, sizeof NX[i]); break; } pthread_mutex_unlock(&NETM); }
static void ns_set_keepalive(const char *id, int ka){ pthread_mutex_lock(&NETM); for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !strcmp(NSL[i].id, id)){ NX[i].keepalive = ka; NX[i].last_tx = now(); break; } pthread_mutex_unlock(&NETM); }
static void ns_touch(const char *id){ pthread_mutex_lock(&NETM); for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !strcmp(NSL[i].id, id)){ NX[i].last_tx = now(); break; } pthread_mutex_unlock(&NETM); }
static void ns_markclosed(const char *id){ pthread_mutex_lock(&NETM); for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !strcmp(NSL[i].id, id)){ NSL[i].closed = 1; break; } pthread_mutex_unlock(&NETM); }
static void net_post(const char *sub, const char *id, const char *key, char *big, int blen){
  Ev e; memset(&e, 0, sizeof e); e.kind = EV_NET; snprintf(e.sub, sizeof e.sub, "%s", sub); snprintf(e.id, sizeof e.id, "%s", id); if(key) snprintf(e.key, sizeof e.key, "%s", key); e.big = big; e.blen = blen; eq_push(&e);
}

/* ---- HTTP helpers ---- */
static const char *http_reason(int c){
  switch(c){ case 200: return "OK"; case 201: return "Created"; case 202: return "Accepted"; case 204: return "No Content"; case 301: return "Moved Permanently"; case 302: return "Found";
    case 304: return "Not Modified"; case 400: return "Bad Request"; case 401: return "Unauthorized"; case 403: return "Forbidden"; case 404: return "Not Found"; case 405: return "Method Not Allowed";
    case 409: return "Conflict"; case 413: return "Payload Too Large"; case 500: return "Internal Server Error"; case 501: return "Not Implemented"; case 503: return "Service Unavailable"; }
  return "Status";
}
static char *hdr_find(const char *hdrs, const char *name){   /* value of a header in a block of lines (malloc) or NULL */
  size_t nl = strlen(name); const char *p = hdrs;
  while(*p){
    const char *e = strstr(p, "\r\n"); size_t ll = e ? (size_t)(e - p) : strlen(p);
    if(ll > nl && p[nl] == ':' && !strncasecmp(p, name, nl)){ const char *v = p + nl + 1; while(*v == ' ' || *v == '\t') v++; size_t vl = (size_t)(p + ll - v); char *r = malloc(vl + 1); memcpy(r, v, vl); r[vl] = 0; return r; }
    if(!e) break; p = e + 2;
  }
  return NULL;
}
static char *hdr_find_n(const char *m, int hl, const char *name){ char *h = malloc((size_t)hl + 1); memcpy(h, m, (size_t)hl); h[hl] = 0; char *r = hdr_find(h, name); free(h); return r; }   /* looks only inside the head */
/* reads a whole HTTP head (+ body by Content-Length). Returns malloc'd buffer (head, NUL, body); *hl = head length, *bl = body length. NULL on error/timeout. */
static char *http_read_msg(sock_t c, int tmo_ms, size_t maxbody, int until_close, int *hl, int *bl){
  size_t cap = 8192, n = 0; char *b = malloc(cap + 1); int hend = -1; double t0 = now();
  for(;;){
    if(hend < 0){ for(size_t i = 3; i < n; i++) if(b[i - 3] == '\r' && b[i - 2] == '\n' && b[i - 1] == '\r' && b[i] == '\n'){ hend = (int)i + 1; break; } }
    if(hend >= 0 && !until_close){
      char *cl = hdr_find_n(b, hend, "Content-Length"); size_t want = cl ? (size_t)atoll(cl) : 0; free(cl);
      if(want > maxbody){ free(b); return NULL; }
      if(n >= (size_t)hend + want){ *hl = hend; *bl = (int)want; b[n] = 0; return b; }
    }
    if(hend < 0 && n > 16384){ free(b); return NULL; }
    if(n > maxbody + 20000){ free(b); return NULL; }
    int left = tmo_ms - (int)((now() - t0) * 1000); if(left <= 0){ free(b); return NULL; }
    if(wait_fd(c, 0, left) <= 0){ free(b); return NULL; }
    if(n + 4096 > cap){ cap *= 2; b = realloc(b, cap + 1); }
    int k = (int)recv(c, b + n, 4096, 0);
    if(k < 0){ free(b); return NULL; }
    if(k == 0){ if(hend >= 0 && until_close){ *hl = hend; *bl = (int)(n - (size_t)hend); b[n] = 0; return b; } if(hend >= 0){ *hl = hend; *bl = (int)(n - (size_t)hend); b[n] = 0; return b; } free(b); return NULL; }
    n += (size_t)k;
  }
}
static int http_unchunk(const char *in, int n, char **out){   /* decodes Transfer-Encoding: chunked; returns length or -1 */
  char *o = malloc((size_t)n + 1); int ol = 0; int i = 0;
  while(i < n){
    int sz = 0, got = 0; while(i < n && isxdigit((unsigned char)in[i])){ int d = in[i] <= '9' ? in[i] - '0' : (in[i] | 32) - 'a' + 10; sz = sz * 16 + d; i++; got = 1; }
    if(!got){ free(o); return -1; }
    while(i < n && in[i] != '\n') i++; i++;
    if(sz == 0) break;
    if(i + sz > n){ free(o); return -1; }
    memcpy(o + ol, in + i, (size_t)sz); ol += sz; i += sz; if(i < n && in[i] == '\r') i++; if(i < n && in[i] == '\n') i++;
  }
  o[ol] = 0; *out = o; return ol;
}
static int ci_has(const char *h, const char *nd){ size_t l = strlen(nd); for(; *h; h++) if(!strncasecmp(h, nd, l)) return 1; return 0; }   /* case-insensitive search (the GNU one is missing on MinGW) */
typedef struct { int status; char *body; int blen; } HttpRes;
/* GIL must be released. Returns 0 ok, else err filled. */
static int http_do(const char *method, const char *url, const char *rb, int rbl, const char *ctype, const char *hdrs, int tmo, HttpRes *out, char *err, size_t en){
  if(!strncasecmp(url, "https://", 8)){ snprintf(err, en, "https is not supported: this build has no TLS"); return -1; }
  if(strncasecmp(url, "http://", 7)){ snprintf(err, en, "Url must start with http://"); return -1; }
  const char *p = url + 7; const char *sl = strchr(p, '/'); size_t hl = sl ? (size_t)(sl - p) : strlen(p);
  char host[256]; if(hl == 0 || hl >= sizeof host){ snprintf(err, en, "bad Url"); return -1; } memcpy(host, p, hl); host[hl] = 0;
  const char *path = sl ? sl : "/"; int port = 80; char *colon = strrchr(host, ':'); if(colon && !strchr(colon, ']')){ port = atoi(colon + 1); *colon = 0; }
  if(port < 1 || port > 65535){ snprintf(err, en, "bad port in Url"); return -1; }
  for(const char *q = path; *q; q++) if(*q == '\r' || *q == '\n' || *q == ' '){ snprintf(err, en, "bad characters in the Url path (encode spaces as %%20)"); return -1; }
  sock_t s = net_connect(host, port, tmo, err, en); if(s == SOCK_BAD) return -1;
  Buf b = {0}; bs(&b, method); bc(&b, ' '); bs(&b, path); bs(&b, " HTTP/1.1\r\nHost: "); bs(&b, host); bs(&b, "\r\nUser-Agent: logl/" LOGL_VERSION "\r\nConnection: close\r\nAccept: */*\r\n");
  if(rb){ char t[80]; snprintf(t, sizeof t, "Content-Length: %d\r\n", rbl); bs(&b, t); if(ctype && *ctype){ bs(&b, "Content-Type: "); bs(&b, ctype); bs(&b, "\r\n"); } }
  if(hdrs && *hdrs){ bs(&b, hdrs); }
  bs(&b, "\r\n"); if(rb && rbl) bcat(&b, rb, rbl);
  char *req = btake(&b); int rl = b.n;
  if(net_sendall(s, req, (size_t)rl)){ free(req); sclose(s); snprintf(err, en, "send failed"); return -1; }
  free(req);
  int h = 0, bl = 0; char *msg = http_read_msg(s, tmo, 4u << 20, 1, &h, &bl); sclose(s);
  if(!msg){ snprintf(err, en, "no valid answer (timeout, or the reply is larger than 4 MB)"); return -1; }
  if(strncmp(msg, "HTTP/", 5)){ free(msg); snprintf(err, en, "the server did not answer with HTTP"); return -1; }
  const char *sp = strchr(msg, ' '); out->status = sp ? atoi(sp + 1) : 0;
  char *te = hdr_find_n(msg, h, "Transfer-Encoding"); int chunked = te && ci_has(te, "chunked"); free(te);
  if(chunked){ char *dec; int dl = http_unchunk(msg + h, bl, &dec); free(msg); if(dl < 0){ snprintf(err, en, "bad chunked reply"); return -1; } out->body = dec; out->blen = dl; }
  else { char *bd = malloc((size_t)bl + 1); memcpy(bd, msg + h, (size_t)bl); bd[bl] = 0; free(msg); out->body = bd; out->blen = bl; }
  return 0;
}
static void into_named(Stmt *x, const char *key, Val v){
  const char *to = og(x, key); if(!to){ vdrop(v); return; }
  if(!shas(T->cur, to)){ vdrop(v); lerr("Undeclared variable: %s", to); }
  ssetv(T->cur, to, v);
}
static int hdr_ok(const char *v){ for(; *v; v++) if(*v == '\r' || *v == '\n') return 0; return 1; }
static void do_http(Stmt *x){
  const char *w = hw_(x, 1); int post = !strcasecmp(w, "post");
  if(!post && strcasecmp(w, "get")) lerr("Unknown Http operation: %s (valid: Get, Post)", w);
  net_perm(post ? "Http:Post" : "Http:Get");
  /* Language rule 17: "//" inside a quoted text starts a comment, so "http://..." cannot be written. The scheme is therefore optional:
   * Url;127.0.0.1:8080/path (http is assumed), or Host;h + Port;n + Path;/p. */
  const char *uo = og(x, "url"), *ho_ = og(x, "host"); char *url;
  if(uo){ char *u = fm(uo); if(strstr(u, "://")) url = u; else { Buf ub = {0}; bs(&ub, "http://"); bs(&ub, u); free(u); url = btake(&ub); } }
  else if(ho_){ char *h_ = fm(ho_); const char *po_ = og(x, "path"); char *pa_ = po_ ? fm(po_) : xs("/"); int pt_ = opt_int(x, "port", 80); char pb_[16]; snprintf(pb_, sizeof pb_, "%d", pt_);
    Buf ub = {0}; bs(&ub, "http://"); bs(&ub, h_); bc(&ub, ':'); bs(&ub, pb_); if(pa_[0] != '/') bc(&ub, '/'); bs(&ub, pa_); free(h_); free(pa_); url = btake(&ub); }
  else lerr("Http: Url is missing (for example Url;127.0.0.1:8080/path, or Host;h with Port;n and Path;/p)");
  int tmo = opt_int(x, "timeout", 5000); if(tmo < 100 || tmo > 120000) lerr("Http: Timeout must be 100-120000 ms");
  char *body = NULL; int bl = 0; const char *to_ = og(x, "text"); if(post && to_){ body = fm(to_); bl = (int)strlen(body); } else if(post){ body = xs(""); }
  char *ct = NULL; const char *cto = og(x, "type"); if(cto) ct = fm(cto);
  Buf hb = {0};
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "header")){ char *hv = fm(x->ov[i]); if(!hdr_ok(hv)){ free(hv); lerr("Http: Header cannot contain line breaks"); } bs(&hb, hv); bs(&hb, "\r\n"); free(hv); }
  char *hdrs = btake(&hb);
  HttpRes r; memset(&r, 0, sizeof r); char err[200]; err[0] = 0;
  pthread_mutex_unlock(&GIL);
  int rc = http_do(post ? "POST" : "GET", url, body, bl, ct, hdrs, tmo, &r, err, sizeof err);
  gil_lock();
  free(url); free(body); free(ct); free(hdrs);
  if(rc) lerr("Http: %s", err);
  into_named(x, "status", Vn(r.status)); into(x, Vsn(r.body, r.blen)); free(r.body);
}

/* ---- SHA-1 and Base64 (needed by the WebSocket handshake; no library) ---- */
#define ROL32(v, b) (((v) << (b)) | ((v) >> (32 - (b))))
static void sha1(const unsigned char *d, size_t n, unsigned char out[20]){
  uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
  size_t total = ((n + 8) / 64 + 1) * 64; unsigned char *m = calloc(total, 1); memcpy(m, d, n); m[n] = 0x80;
  uint64_t bits = (uint64_t)n * 8; for(int i = 0; i < 8; i++) m[total - 1 - (size_t)i] = (unsigned char)(bits >> (8 * i));
  for(size_t off = 0; off < total; off += 64){
    uint32_t w[80]; for(int i = 0; i < 16; i++) w[i] = (uint32_t)m[off + 4 * (size_t)i] << 24 | (uint32_t)m[off + 4 * (size_t)i + 1] << 16 | (uint32_t)m[off + 4 * (size_t)i + 2] << 8 | m[off + 4 * (size_t)i + 3];
    for(int i = 16; i < 80; i++) w[i] = ROL32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], dd = h[3], e = h[4];
    for(int i = 0; i < 80; i++){
      uint32_t f, k;
      if(i < 20){ f = (b & c) | (~b & dd); k = 0x5A827999u; } else if(i < 40){ f = b ^ c ^ dd; k = 0x6ED9EBA1u; }
      else if(i < 60){ f = (b & c) | (b & dd) | (c & dd); k = 0x8F1BBCDCu; } else { f = b ^ c ^ dd; k = 0xCA62C1D6u; }
      uint32_t t = ROL32(a, 5) + f + e + k + w[i]; e = dd; dd = c; c = ROL32(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += dd; h[4] += e;
  }
  free(m); for(int i = 0; i < 5; i++){ out[4 * i] = (unsigned char)(h[i] >> 24); out[4 * i + 1] = (unsigned char)(h[i] >> 16); out[4 * i + 2] = (unsigned char)(h[i] >> 8); out[4 * i + 3] = (unsigned char)h[i]; }
}
static void b64enc(const unsigned char *d, int n, char *out){
  static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; int o = 0;
  for(int i = 0; i < n; i += 3){
    uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
    out[o++] = T[(v >> 18) & 63]; out[o++] = T[(v >> 12) & 63]; out[o++] = i + 1 < n ? T[(v >> 6) & 63] : '='; out[o++] = i + 2 < n ? T[v & 63] : '=';
  }
  out[o] = 0;
}
static pthread_mutex_t SENDM = PTHREAD_MUTEX_INITIALIZER;   /* WebSocket/MQTT frames from two threads must not interleave */
static int net_send_locked(sock_t s, const char *d, size_t n){ pthread_mutex_lock(&SENDM); int r = net_sendall(s, d, n); pthread_mutex_unlock(&SENDM); return r; }

/* ---- WebSocket (RFC 6455): server side, text/binary messages up to 1 MB, fragmentation, ping/pong, close ---- */
static int ws_frame(int op, const unsigned char *d, int n, unsigned char **out){   /* unmasked server frame; returns length */
  unsigned char *f = malloc((size_t)n + 10); int h = 0; f[h++] = (unsigned char)(0x80 | op);
  if(n < 126) f[h++] = (unsigned char)n; else if(n < 65536){ f[h++] = 126; f[h++] = (unsigned char)(n >> 8); f[h++] = (unsigned char)n; }
  else { f[h++] = 127; for(int i = 7; i >= 0; i--) f[h++] = (unsigned char)(((uint64_t)n >> (8 * i)) & 255); }
  if(n) memcpy(f + h, d, (size_t)n); *out = f; return h + n;
}
/* parses the frames buffered in x. Called with NETM held (memory work only): events are posted, replies are collected in *reply */
static void ws_parse(NetX *x, const char *id, Buf *reply, int *closeit){
  for(;;){
    if(x->n < 2) return;
    unsigned char b0 = x->b[0], b1 = x->b[1]; int fin = b0 & 0x80, op = b0 & 15; uint64_t len = b1 & 0x7f; int hdr = 2;
    if(!(b1 & 0x80)){ *closeit = 1; return; }   /* RFC: client frames must be masked */
    if(len == 126){ if(x->n < 4) return; len = (uint64_t)x->b[2] << 8 | x->b[3]; hdr = 4; }
    else if(len == 127){ if(x->n < 10) return; len = 0; for(int i = 0; i < 8; i++) len = len << 8 | x->b[2 + i]; hdr = 10; }
    if(len > (1u << 20)){ *closeit = 1; return; }
    if((uint64_t)x->n < (uint64_t)hdr + 4 + len) return;
    const unsigned char *mk = x->b + hdr, *pl = x->b + hdr + 4; unsigned char *p = malloc((size_t)len + 1);
    for(uint64_t i = 0; i < len; i++) p[i] = pl[i] ^ mk[i & 3];
    p[len] = 0;
    if(op == 0 || op == 1 || op == 2){
      if(op != 0){ free(x->msg); x->msg = NULL; x->mlen = 0; x->mop = op; }
      if(op == 0 && !x->mop){ free(p); *closeit = 1; return; }
      if((uint64_t)x->mlen + len > (1u << 20)){ free(p); *closeit = 1; return; }
      x->msg = realloc(x->msg, (size_t)x->mlen + (size_t)len + 1); memcpy(x->msg + x->mlen, p, (size_t)len); x->mlen += (int)len; x->msg[x->mlen] = 0;
      if(fin){ char *copy = malloc((size_t)x->mlen + 1); memcpy(copy, x->msg, (size_t)x->mlen + 1); net_post("wsmsg", id, NULL, copy, x->mlen); free(x->msg); x->msg = NULL; x->mlen = 0; x->mop = 0; }
      free(p);
    } else if(op == 9){ if(len <= 125){ unsigned char *f; int fl = ws_frame(10, p, (int)len, &f); bcat(reply, (const char *)f, fl); free(f); } free(p); }   /* ping -> pong */
    else if(op == 10){ free(p); }
    else if(op == 8){ unsigned char *f; int fl = ws_frame(8, p, len >= 2 ? 2 : 0, &f); bcat(reply, (const char *)f, fl); free(f); free(p); *closeit = 1; return; }
    else { free(p); *closeit = 1; return; }
    int used = hdr + 4 + (int)len; memmove(x->b, x->b + used, (size_t)(x->n - used)); x->n -= used;
  }
}

/* ---- MQTT 3.1.1 client: QoS 0 publish/subscribe (QoS 1 messages from the broker are acknowledged) ---- */
static void mq_len(Buf *b, int n){ do { int d = n % 128; n /= 128; if(n) d |= 128; bc(b, (char)d); } while(n); }
static void mq_str(Buf *b, const char *s){ int l = (int)strlen(s); bc(b, (char)(l >> 8)); bc(b, (char)l); bcat(b, s, l); }
static void mqtt_parse(NetX *x, const char *id, Buf *reply, int *closeit){
  for(;;){
    if(x->n < 2) return;
    int rem = 0, mult = 1, lb = 0, done = 0;
    for(int i = 1; i < 5 && i < x->n; i++){ rem += (x->b[i] & 127) * mult; mult *= 128; lb++; if(!(x->b[i] & 128)){ done = 1; break; } }
    if(!done){ if(lb >= 4) *closeit = 1; return; }
    int total = 1 + lb + rem; if(rem > (1 << 20)){ *closeit = 1; return; }
    if(x->n < total) return;
    unsigned char b0 = x->b[0]; const unsigned char *body = x->b + 1 + lb; int type = b0 >> 4;
    if(type == 3){   /* PUBLISH */
      int qos = (b0 >> 1) & 3; if(rem < 2){ *closeit = 1; return; }
      int tl = body[0] << 8 | body[1], pos = 2 + tl; if(pos > rem){ *closeit = 1; return; }
      int pid = 0; if(qos > 0){ if(pos + 2 > rem){ *closeit = 1; return; } pid = body[pos] << 8 | body[pos + 1]; pos += 2; }
      Buf mb = {0}; bcat(&mb, (const char *)body + 2, tl); bc(&mb, '\n'); bcat(&mb, (const char *)body + pos, rem - pos); int ml = mb.n; char *big = btake(&mb);
      net_post("message", id, NULL, big, ml);
      if(qos == 1){ char ack[4] = { 0x40, 2, (char)(pid >> 8), (char)pid }; bcat(reply, ack, 4); }
    }   /* CONNACK/SUBACK/PINGRESP/PUBACK... need no action */
    memmove(x->b, x->b + total, (size_t)(x->n - total)); x->n -= total;
  }
}
static void net_keepalive(void){   /* PINGREQ at half of the keepalive interval */
  sock_t ps[NETMAX]; int np = 0; double t = now();
  pthread_mutex_lock(&NETM);
  for(int i = 0; i < NETMAX; i++) if(NSL[i].kind == NS_MQTT && NX[i].keepalive > 0 && t - NX[i].last_tx > NX[i].keepalive * 0.5){ NX[i].last_tx = t; ps[np++] = NSL[i].s; }
  pthread_mutex_unlock(&NETM);
  for(int i = 0; i < np; i++){ const char pr[2] = { (char)0xC0, 0 }; net_send_locked(ps[i], pr, 2); }
}

/* ---- polling thread: accepts connections, reads data / requests / frames and posts events ---- */
static void *netpoll_main(void *a_){
  (void)a_;
  while(!S.stop){
    fd_set rf; FD_ZERO(&rf); sock_t mx = 0; int any = 0;
    pthread_mutex_lock(&NETM);
    for(int i = 0; i < NETMAX; i++){
      NetS *n = &NSL[i]; if(!n->kind || n->closed) continue;
      int want = n->kind == NS_LISTEN || n->kind == NS_HTTP || n->kind == NS_WS || n->kind == NS_MQTT || (n->kind == NS_UDP && net_has[NE_UDP]) || (n->kind == NS_CONN && net_has[NE_DATA]);
#ifndef _WIN32
      if(n->s >= FD_SETSIZE) want = 0;
#endif
      if(want){ FD_SET(n->s, &rf); if(n->s > mx) mx = n->s; any = 1; }
    }
    pthread_mutex_unlock(&NETM);
    if(!any){ usleep(20000); continue; }
    net_keepalive();
    struct timeval tv; tv.tv_sec = 0; tv.tv_usec = 20000;
    int r = select((int)mx + 1, &rf, NULL, NULL, &tv); if(r <= 0) continue;
    NetS ready[NETMAX]; int nr = 0;
    pthread_mutex_lock(&NETM);
    for(int i = 0; i < NETMAX; i++) if(NSL[i].kind && !NSL[i].closed && FD_ISSET(NSL[i].s, &rf)) ready[nr++] = NSL[i];
    pthread_mutex_unlock(&NETM);
    for(int i = 0; i < nr; i++){
      NetS *n = &ready[i];
      if(n->kind == NS_LISTEN || n->kind == NS_HTTP){
        sock_t c = accept(n->s, NULL, NULL); if(c == SOCK_BAD) continue;
        if(n->kind == NS_LISTEN){
          char cid[40]; snprintf(cid, sizeof cid, "%.24s.%d", n->id, ++net_seq);
          if(ns_add(NS_CONN, cid, c) != 0){ sclose(c); continue; }
          if(net_has[NE_CONNECTION]) net_post("connection", n->id, cid, NULL, 0);
          else { pthread_mutex_lock(&NETM); for(int k = 0; k < NETMAX; k++) if(NSL[k].kind == NS_LISTEN && !strcmp(NSL[k].id, n->id) && NSL[k].npend < 16){ snprintf(NSL[k].pend[NSL[k].npend++], 40, "%s", cid); break; } pthread_mutex_unlock(&NETM); }
        } else {
          int hl = 0, bl = 0; char *m = http_read_msg(c, 2000, 1u << 20, 0, &hl, &bl);
          if(!m){ const char *e = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; net_sendall(c, e, strlen(e)); sclose(c); continue; }
          char meth[16] = "", target[2048] = ""; if(sscanf(m, "%15s %2047s", meth, target) != 2){ free(m); sclose(c); continue; }
          char *te = hdr_find_n(m, hl, "Transfer-Encoding"); if(te){ free(te); free(m); const char *e = "HTTP/1.1 501 Not Implemented\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; net_sendall(c, e, strlen(e)); sclose(c); continue; }
          char *q = strchr(target, '?'); const char *query = ""; if(q){ *q = 0; query = q + 1; }
          char *up = hdr_find_n(m, hl, "Upgrade");
          if(up && ci_has(up, "websocket")){   /* WebSocket handshake */
            char *key = hdr_find_n(m, hl, "Sec-WebSocket-Key"); free(up); free(m);
            if(!key || !(net_has[NE_WSOPEN] || net_has[NE_WSMSG])){ free(key); const char *e = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; net_sendall(c, e, strlen(e)); sclose(c); continue; }
            size_t kl = strlen(key); while(kl && (key[kl - 1] == ' ' || key[kl - 1] == '\t')) key[--kl] = 0;
            Buf kb = {0}; bs(&kb, key); bs(&kb, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"); char *kc = btake(&kb); unsigned char dg[20]; sha1((const unsigned char *)kc, (size_t)kb.n, dg); char ac[40]; b64enc(dg, 20, ac); free(kc); free(key);
            char resp[256]; snprintf(resp, sizeof resp, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", ac);
            char wid[40]; snprintf(wid, sizeof wid, "w%d", ++net_seq);
            if(ns_add(NS_WS, wid, c) != 0){ sclose(c); continue; }
            net_send_locked(c, resp, strlen(resp));
            char *pcopy = malloc(strlen(target) + 1); strcpy(pcopy, target); net_post("wsopen", wid, NULL, pcopy, (int)strlen(target));
            continue;
          }
          free(up);
          if(!net_has[NE_REQUEST]){ free(m); const char *e = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; net_sendall(c, e, strlen(e)); sclose(c); continue; }
          Buf pb = {0}; bs(&pb, meth); bc(&pb, '\n'); bs(&pb, target); bc(&pb, '\n'); bs(&pb, query); bc(&pb, '\n'); bcat(&pb, m + hl, bl);
          int plen = pb.n; char *payload = btake(&pb); free(m);
          char rid[40]; snprintf(rid, sizeof rid, "r%d", ++net_seq);
          if(ns_add(NS_RESP, rid, c) != 0){ free(payload); sclose(c); continue; }
          net_post("request", rid, NULL, payload, plen);
        }
      } else if(n->kind == NS_UDP){
        char buf[65536]; struct sockaddr_in fa; socklen_t fl = sizeof fa;
        int k = (int)recvfrom(n->s, buf, sizeof buf, 0, (struct sockaddr *)&fa, &fl); if(k < 0) continue;
        char from[64], ip[40]; inet_ntop(AF_INET, &fa.sin_addr, ip, sizeof ip); snprintf(from, sizeof from, "%s:%d", ip, ntohs(fa.sin_port));
        char *d = malloc((size_t)k + 1); memcpy(d, buf, (size_t)k); d[k] = 0; net_post("udp", n->id, from, d, k);
      } else if(n->kind == NS_CONN){
        char buf[4096]; int k = (int)recv(n->s, buf, sizeof buf, 0);
        if(k > 0){ char *d = malloc((size_t)k + 1); memcpy(d, buf, (size_t)k); d[k] = 0; net_post("data", n->id, NULL, d, k); }
        else { ns_markclosed(n->id); net_post("closed", n->id, NULL, NULL, 0); }
      } else if(n->kind == NS_WS || n->kind == NS_MQTT){
        unsigned char tmp[16384]; int k = (int)recv(n->s, (char *)tmp, sizeof tmp, 0);
        int closeit = 0; Buf reply = {0};
        if(k <= 0) closeit = 1;
        else {
          pthread_mutex_lock(&NETM);
          if(NSL[n->idx].kind == n->kind && !strcmp(NSL[n->idx].id, n->id)){
            NetX *x = &NX[n->idx];
            if(x->n + k > (1 << 21)) closeit = 1;
            else { x->b = realloc(x->b, (size_t)(x->n + k)); memcpy(x->b + x->n, tmp, (size_t)k); x->n += k;
                   if(n->kind == NS_WS) ws_parse(x, n->id, &reply, &closeit); else mqtt_parse(x, n->id, &reply, &closeit); }
          }
          pthread_mutex_unlock(&NETM);
        }
        int rl = reply.n; char *rp = btake(&reply);
        if(rl) net_send_locked(n->s, rp, (size_t)rl);
        free(rp);
        if(closeit){ net_post(n->kind == NS_WS ? "wsclose" : "closed", n->id, NULL, NULL, 0); ns_del(n->id); }
      }
    }
  }
  return NULL;
}
static void net_start(void){
  if(net_started) return; net_started = 1;
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20); pthread_create(&th, &at, netpoll_main, NULL);
}
/* called by the event thread after an On:Net("Request") handler: if it did not answer, reply 204 */
static void net_req_done(const char *rid){
  NetS n; if(!ns_get(rid, &n)) { cur_resp[0] = 0; return; }
  const char *e = "HTTP/1.1 204 No Content\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; net_sendall(n.s, e, strlen(e)); ns_del(rid); cur_resp[0] = 0;
}

/* ---- Net:Tcp / Net:Udp / Net:Http / Net:Respond ---- */
static char *net_idopt(Stmt *x){ const char *s = og(x, "id"); if(!s) lerr("Net: Id is missing (a name you choose, for example Id;c)"); char *i = fm(s); if(!*i || strlen(i) > 30){ free(i); lerr("Net: Id must be 1-30 characters"); } return i; }
static void net_getsock(const char *id, int kind, NetS *n, const char *who){
  if(!ns_get(id, n) || n->kind != kind) lerr("%s: '%s' is not open", who, id);
}
static void do_ws(Stmt *x){
  net_perm("Net:Ws"); const char *op = x->no ? x->o[0].v[0] : "";
  if(!strcasecmp(op, "send") || !strcasecmp(op, "broadcast")){
    int bc_ = !strcasecmp(op, "broadcast"); char *id = bc_ ? xs("") : net_idopt(x);
    unsigned char *buf = malloc(NETBIG); int len = collect_bytes(x, buf, NETBIG); int bin = 0;
    for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "byte") || !strcasecmp(x->o[i].v[0], "bytes")) bin = 1;
    unsigned char *f; int fl = ws_frame(bin ? 2 : 1, buf, len, &f); free(buf);
    if(bc_){
      sock_t ss[NETMAX]; int ns = 0; pthread_mutex_lock(&NETM); for(int i = 0; i < NETMAX; i++) if(NSL[i].kind == NS_WS) ss[ns++] = NSL[i].s; pthread_mutex_unlock(&NETM);
      for(int i = 0; i < ns; i++) net_send_locked(ss[i], (const char *)f, (size_t)fl);
    } else {
      NetS n; if(!ns_get(id, &n) || n.kind != NS_WS){ free(f); lerr("Net:Ws: '%s' is not an open WebSocket", id); }
      if(net_send_locked(n.s, (const char *)f, (size_t)fl)){ free(f); lerr("Net:Ws: send failed (the browser closed?)"); }
    }
    free(f); free(id); return;
  }
  if(!strcasecmp(op, "close")){
    char *id = net_idopt(x); NetS n; if(ns_get(id, &n) && n.kind == NS_WS){ unsigned char *f; int fl = ws_frame(8, (const unsigned char *)"\x03\xe8", 2, &f); net_send_locked(n.s, (const char *)f, (size_t)fl); free(f); ns_del(id); }
    free(id); return;
  }
  lerr("Unknown Net:Ws operation: %s (valid: Send, Broadcast, Close)", op);
}
static void do_mqtt(Stmt *x){
  const char *w = hw_(x, 1); net_perm("Mqtt"); char *id = net_idopt(x);
  if(!strcasecmp(w, "connect")){
    const char *ho = og(x, "host"); if(!ho) lerr("Mqtt: Host is missing"); char *host = fm(ho); int port = opt_int(x, "port", 1883), ka = opt_int(x, "keepalive", 30), tmo = opt_int(x, "timeout", 5000);
    if(port < 1 || port > 65535) lerr("Mqtt: Port must be 1-65535"); if(ka < 0 || ka > 65535) lerr("Mqtt: Keepalive must be 0-65535 seconds");
    const char *co = og(x, "client"), *uo = og(x, "user"), *po = og(x, "pass");
    char dflt[32]; snprintf(dflt, sizeof dflt, "logl-%06x", (unsigned)(now() * 1000.0) & 0xffffff);
    char *client = co ? fm(co) : xs(dflt), *user = uo ? fm(uo) : NULL, *pass = po ? fm(po) : NULL;
    if(pass && !user) lerr("Mqtt: Pass needs User");
    Buf b = {0}; mq_str(&b, "MQTT"); bc(&b, 4); bc(&b, (char)(0x02 | (user ? 0x80 : 0) | (pass ? 0x40 : 0))); bc(&b, (char)(ka >> 8)); bc(&b, (char)ka);
    mq_str(&b, client); if(user) mq_str(&b, user); if(pass) mq_str(&b, pass);
    int bl = b.n; char *body = btake(&b); Buf pk = {0}; bc(&pk, 0x10); mq_len(&pk, bl); bcat(&pk, body, bl); free(body); int pl = pk.n; char *pkt = btake(&pk);
    free(client); free(user); free(pass);
    char err[200]; err[0] = 0; unsigned char ack[4]; int got = 0;
    pthread_mutex_unlock(&GIL);
    sock_t s = net_connect(host, port, tmo, err, sizeof err);
    if(s != SOCK_BAD){
      if(net_sendall(s, pkt, (size_t)pl)) snprintf(err, sizeof err, "send failed");
      else { double t0 = now(); while(got < 4 && (now() - t0) * 1000 < tmo){ if(wait_fd(s, 0, 200) > 0){ int k = (int)recv(s, (char *)ack + got, 4 - got, 0); if(k <= 0) break; got += k; } } if(got < 4) snprintf(err, sizeof err, "the broker did not answer (timeout)"); }
      if(err[0]){ sclose(s); s = SOCK_BAD; }
    }
    gil_lock(); free(host); free(pkt);
    if(s == SOCK_BAD) lerr("Mqtt: %s", err);
    if(ack[0] != 0x20 || ack[1] != 2){ sclose(s); lerr("Mqtt: the server did not answer with MQTT"); }
    if(ack[3] != 0){ sclose(s); static const char *why[] = { "", "unacceptable protocol version", "client identifier rejected", "server unavailable", "bad user name or password", "not authorized" }; lerr("Mqtt: the broker refused the connection (code %d: %s)", ack[3], ack[3] < 6 ? why[ack[3]] : "unknown"); }
    int r = ns_add(NS_MQTT, id, s); if(r){ sclose(s); lerr(r == -2 ? "Net: the Id is already in use" : "Net: too many open sockets"); }
    ns_set_keepalive(id, ka); net_start(); free(id); return;
  }
  NetS n; if(!ns_get(id, &n) || n.kind != NS_MQTT) lerr("Mqtt: '%s' is not connected", id);
  if(!strcasecmp(w, "close")){ const char dc[2] = { (char)0xE0, 0 }; net_send_locked(n.s, dc, 2); ns_del(id); free(id); return; }
  const char *to = og(x, "topic"); if(!to) lerr("Mqtt: Topic is missing"); char *topic = fm(to); int tl = (int)strlen(topic);
  if(tl < 1 || tl > 65535){ free(topic); lerr("Mqtt: Topic must be 1-65535 bytes"); }
  Buf pk = {0};
  if(!strcasecmp(w, "publish")){
    if(strchr(topic, '+') || strchr(topic, '#')){ free(topic); lerr("Mqtt:Publish: the Topic cannot contain + or # (they are for Subscribe)"); }
    unsigned char *buf = malloc(NETBIG); int len = collect_bytes(x, buf, NETBIG); int retain = opt_int(x, "retain", 0) != 0;
    bc(&pk, (char)(0x30 | retain)); mq_len(&pk, 2 + tl + len); mq_str(&pk, topic); bcat(&pk, (const char *)buf, len); free(buf);
  } else if(!strcasecmp(w, "subscribe") || !strcasecmp(w, "unsubscribe")){
    static int pid; pid = pid % 65535 + 1; int sub = !strcasecmp(w, "subscribe");
    bc(&pk, sub ? (char)0x82 : (char)0xA2); mq_len(&pk, 2 + 2 + tl + (sub ? 1 : 0)); bc(&pk, (char)(pid >> 8)); bc(&pk, (char)pid); mq_str(&pk, topic); if(sub) bc(&pk, 0);
  } else { free(topic); lerr("Unknown Mqtt operation: %s (valid: Connect, Subscribe, Unsubscribe, Publish, Close)", w); }
  int pl = pk.n; char *pkt = btake(&pk); free(topic);
  pthread_mutex_unlock(&GIL); int rc = net_send_locked(n.s, pkt, (size_t)pl); gil_lock(); free(pkt);
  if(rc) lerr("Mqtt: send failed (the broker closed the connection?)");
  ns_touch(id); free(id);
}
static void net_close_op(const char *id){ ns_del(id); }
static void do_net(Stmt *x){
  const char *w = hw_(x, 1);
  if(!strcasecmp(w, "ws")){ do_ws(x); return; }
  /* ---------------- Net:Respond ---------------- */
  if(!strcasecmp(w, "respond")){
    net_perm("Net:Respond"); if(!cur_resp[0]) lerr("Net:Respond can only be used inside On:Net(\"Request\")");
    int code = opt_int(x, "status", 200); if(code < 100 || code > 599) lerr("Net:Respond: Status must be 100-599");
    const char *to_ = og(x, "text"); char *body = to_ ? fm(to_) : xs("");
    const char *co = og(x, "type"); char *ct = co ? fm(co) : xs("text/plain; charset=utf-8");
    Buf hb = {0}; char t[200]; snprintf(t, sizeof t, "HTTP/1.1 %d %s\r\n", code, http_reason(code)); bs(&hb, t);
    bs(&hb, "Content-Type: "); if(!hdr_ok(ct)){ free(body); free(ct); lerr("Net:Respond: Type cannot contain line breaks"); } bs(&hb, ct); bs(&hb, "\r\n");
    for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "header")){ char *hv = fm(x->ov[i]); if(!hdr_ok(hv)){ free(hv); free(body); free(ct); lerr("Net:Respond: Header cannot contain line breaks"); } bs(&hb, hv); bs(&hb, "\r\n"); free(hv); }
    snprintf(t, sizeof t, "Content-Length: %d\r\nConnection: close\r\n\r\n", (int)strlen(body)); bs(&hb, t); bs(&hb, body);
    int hl = hb.n; char *resp = btake(&hb); NetS n; int ok = ns_get(cur_resp, &n);
    if(ok){ net_sendall(n.s, resp, (size_t)hl); ns_del(cur_resp); }
    cur_resp[0] = 0; free(resp); free(body); free(ct);
    return;
  }
  /* ---------------- Net:Http (server) ---------------- */
  if(!strcasecmp(w, "http")){
    net_perm("Net:Http"); const char *op = x->no ? x->o[0].v[0] : "";
    if(!strcasecmp(op, "listen")){
      const char *io = og(x, "id"); char *id = io ? fm(io) : xs("http"); const char *bo = og(x, "bind"); char *bind_ = bo ? fm(bo) : xs("127.0.0.1");
      int port = opt_int(x, "port", 8080); if(port < 0 || port > 65535) lerr("Net: Port must be 0-65535 (0 = any free port)");
      char err[160]; int op_ = 0; sock_t s = net_listen_sock(SOCK_STREAM, bind_, port, &op_, err, sizeof err); free(bind_);
      if(s == SOCK_BAD){ free(id); lerr("Net:Http: %s", err); }
      int r = ns_add(NS_HTTP, id, s); if(r){ sclose(s); free(id); lerr(r == -2 ? "Net: the Id is already in use" : "Net: too many open sockets"); }
      free(id); net_start(); if(og(x, "into")) into(x, Vn(op_)); return;
    }
    if(!strcasecmp(op, "close")){ char *id = net_idopt(x); net_close_op(id); free(id); return; }
    lerr("Unknown Net:Http operation: %s (valid: Listen, Close)", op);
  }
  /* ---------------- Net:Tcp / Net:Udp ---------------- */
  int tcp = !strcasecmp(w, "tcp"), udp = !strcasecmp(w, "udp");
  if(!tcp && !udp) lerr("Unknown Net operation: %s (valid: Tcp, Udp, Http, Respond, Ws)", w);
  const char *who = tcp ? "Net:Tcp" : "Net:Udp"; net_perm(who);
  const char *op = x->no ? x->o[0].v[0] : ""; if(!*op) lerr("%s: say what to do, for example %s(\"Close\",\"Id;x\")", who, who);
  char *id = net_idopt(x);
  if(!strcasecmp(op, "close")){ net_close_op(id); free(id); return; }
  if(tcp && !strcasecmp(op, "connect")){
    const char *ho = og(x, "host"); if(!ho) lerr("Net:Tcp: Host is missing"); char *host = fm(ho); int port = opt_int(x, "port", 0); int tmo = opt_int(x, "timeout", 5000);
    if(port < 1 || port > 65535){ free(host); lerr("Net:Tcp: Port must be 1-65535"); }
    char err[200]; err[0] = 0; pthread_mutex_unlock(&GIL); sock_t s = net_connect(host, port, tmo, err, sizeof err); gil_lock(); free(host);
    if(s == SOCK_BAD) lerr("Net:Tcp: %s", err);
    int r = ns_add(NS_CONN, id, s); if(r){ sclose(s); lerr(r == -2 ? "Net: the Id is already in use" : "Net: too many open sockets"); }
    net_start(); free(id); return;
  }
  if((tcp && !strcasecmp(op, "listen")) || (udp && !strcasecmp(op, "open"))){
    const char *bo = og(x, "bind"); char *bind_ = bo ? fm(bo) : xs("127.0.0.1"); int port = opt_int(x, "port", 0);
    if(port < 0 || port > 65535){ free(bind_); lerr("Net: Port must be 0-65535 (0 = any free port)"); }
    char err[160]; int op_ = 0; sock_t s = net_listen_sock(tcp ? SOCK_STREAM : SOCK_DGRAM, bind_, port, &op_, err, sizeof err); free(bind_);
    if(s == SOCK_BAD) lerr("%s: %s", who, err);
    int r = ns_add(tcp ? NS_LISTEN : NS_UDP, id, s); if(r){ sclose(s); lerr(r == -2 ? "Net: that Id is already in use" : "Net: too many open sockets"); }
    net_start(); free(id); if(og(x, "into")) into(x, Vn(op_)); return;
  }
  NetS n;
  if(tcp && !strcasecmp(op, "accept")){
    net_getsock(id, NS_LISTEN, &n, who); into_need(x); int tmo = opt_int(x, "timeout", 0); double t0 = now(); char cid[40] = "";
    for(;;){
      pthread_mutex_lock(&NETM);
      for(int k = 0; k < NETMAX; k++) if(NSL[k].kind == NS_LISTEN && !strcmp(NSL[k].id, id) && NSL[k].npend > 0){ snprintf(cid, sizeof cid, "%s", NSL[k].pend[0]); memmove(NSL[k].pend[0], NSL[k].pend[1], (size_t)(NSL[k].npend - 1) * 40); NSL[k].npend--; break; }
      pthread_mutex_unlock(&NETM);
      if(cid[0] || (now() - t0) * 1000 >= tmo || chk_stop()) break;
      nap(2000);
    }
    free(id); into(x, Vs(cid)); return;
  }
  if(!strcasecmp(op, "send")){
    unsigned char *buf = malloc(NETBIG); int len = collect_bytes(x, buf, NETBIG); if(!len){ free(buf); lerr("%s:Send needs Byte, Bytes or Text", who); }
    if(udp && len > 65000){ free(buf); lerr("Net:Udp: a datagram can carry at most 65000 bytes"); }
    if(tcp){
      net_getsock(id, NS_CONN, &n, who); if(n.closed) lerr("%s: connection '%s' is closed", who, id);
      pthread_mutex_unlock(&GIL); int rc = net_sendall(n.s, (const char *)buf, (size_t)len); gil_lock(); free(buf); if(rc) lerr("%s: send failed (the other side closed?)", who);
    } else {
      net_getsock(id, NS_UDP, &n, who); const char *ho = og(x, "host"); if(!ho) lerr("Net:Udp: Host is missing"); char *host = fm(ho); int port = opt_int(x, "port", 0);
      if(port < 1 || port > 65535){ free(host); free(buf); lerr("Net:Udp: Port must be 1-65535"); }
      struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port);
      if(inet_pton(AF_INET, host, &a.sin_addr) != 1){   /* a name: resolve it */
        struct addrinfo hi, *rs = NULL; memset(&hi, 0, sizeof hi); hi.ai_family = AF_INET; hi.ai_socktype = SOCK_DGRAM;
        pthread_mutex_unlock(&GIL); int gr = getaddrinfo(host, NULL, &hi, &rs); gil_lock();
        if(gr || !rs){ free(host); free(buf); lerr("Net:Udp: could not resolve the host"); } a.sin_addr = ((struct sockaddr_in *)rs->ai_addr)->sin_addr; freeaddrinfo(rs);
      }
      free(host); int sr = (int)sendto(n.s, (const char *)buf, len, 0, (struct sockaddr *)&a, sizeof a); free(buf); if(sr < 0) lerr("Net:Udp: send failed");
    }
    free(id); return;
  }
  if(!strcasecmp(op, "recv")){
    net_getsock(id, tcp ? NS_CONN : NS_UDP, &n, who); into_need(x);
    int cnt = opt_int(x, "count", 4096), tmo = opt_int(x, "timeout", 100); if(cnt < 1 || cnt > 65536) lerr("%s:Recv: Count must be 1-65536", who); if(tmo < 0) tmo = 0;
    if(net_has[tcp ? NE_DATA : NE_UDP]) lerr("%s:Recv cannot be used while an On:Net(\"%s\") handler is registered (the handler receives the data)", who, tcp ? "Data" : "Udp");
    char *buf = malloc((size_t)cnt); int got = 0; char from[64] = "";
    pthread_mutex_unlock(&GIL);
    if(wait_fd(n.s, 0, tmo) > 0){
      if(tcp){ int k = (int)recv(n.s, buf, cnt, 0); if(k > 0) got = k; else got = -1; }
      else { struct sockaddr_in fa; socklen_t fl = sizeof fa; int k = (int)recvfrom(n.s, buf, cnt, 0, (struct sockaddr *)&fa, &fl); if(k >= 0){ got = k; char ip[40]; inet_ntop(AF_INET, &fa.sin_addr, ip, sizeof ip); snprintf(from, sizeof from, "%s:%d", ip, ntohs(fa.sin_port)); } }
    }
    gil_lock();
    if(got < 0){ ns_markclosed(id); got = 0; }   /* peer closed */
    const char *as = og(x, "as");
    if(as && !strcasecmp(as, "text")) into(x, Vsn(buf, got)); else into(x, bytes_list((unsigned char *)buf, got));
    if(udp) into_named(x, "from", Vs(from));
    free(buf); free(id); return;
  }
  if(tcp && !strcasecmp(op, "status")){ net_getsock(id, NS_CONN, &n, who); into_need(x); into(x, Vn(!n.closed)); free(id); return; }
  lerr("Unknown %s operation: %s (valid: %s)", who, op, tcp ? "Connect, Listen, Accept, Send, Recv, Status, Close" : "Open, Send, Recv, Close");
}
static FB *surf_get(const char *id){ for(int i = 0; i < S.nsurf; i++) if(S.surf[i].id && !strcmp(S.surf[i].id, id)) return S.surf[i].fb; return NULL; }
static void do_scr(Stmt *x){
  const char *p = NULL; static const char *OPS[] = {"pixel","rect","line","circle","clear","resolution","text","blit","get","show",NULL};
  for(int i = 0; i < x->h.n && !p; i++) for(int j = 0; OPS[j]; j++) if(!strcasecmp(x->h.v[i], OPS[j])){ p = OPS[j]; break; }
  if(!p) lerr("Unknown screen operation");
  if(S.autowin && strcmp(p, "show")) win_ensure();
  Val a[8]; int na = x->a.n < 8 ? x->a.n : 8; for(int i = 0; i < na; i++) a[i] = ev(x->a.v[i]);
#define A(i) ((i) < na ? dint(tonum(a[i])) : (lerr("Missing arguments in %s", p), 0))
  if(!strcmp(p, "resolution")){
    double w = 320, hh = 180;
    if(x->no && !strcasecmp(x->o[0].v[0], "set")){ w = x->o[0].n > 1 ? evd(x->o[0].v[1]) : 320; hh = x->o[0].n > 2 ? evd(x->o[0].v[2]) : 180; }
    else for(int i = 0; i < x->no; i++){ if(!strcasecmp(x->o[i].v[0], "w") && x->o[i].n > 1) w = evd(x->o[i].v[1]); if(!strcasecmp(x->o[i].v[0], "h") && x->o[i].n > 1) hh = evd(x->o[i].v[1]); }
    S.fb = fb_new(w, hh); return;
  }
  const char *tg = og(x, "target"); if(tg && !surf_get(tg)) lerr("Surface: not found: %s", tg);
  if(!S.fb) S.fb = fb_new(320, 180);
  if(!strcmp(p, "show")){
    if(S.win.on){ present(); return; }
    const char *m = og(x, "mode"); int ansi = m && *m ? !strcasecmp(m, "ansi") : S.ansi;
    char *r = fb_render(S.fb, ansi); Buf b = {0}; if(S.ansi) bs(&b, S.showfirst ? "\x1b[2J\x1b[H" : "\x1b[H"); bs(&b, r);
    S.showfirst = 0; out(btake(&b)); free(r); return;
  }
  FB *fb = tg ? surf_get(tg) : S.fb; Col c = col_(x); const char *st = og(x, "style"); int line = st && !strcasecmp(st, "line");
  if(!strcmp(p, "clear")) fb_rect(fb, 0, 0, fb->w, fb->h, c);
  else if(!strcmp(p, "pixel")) fb_put(fb, A(0), A(1), c);
  else if(!strcmp(p, "rect")){
    ll X = A(0), Y = A(1), W = A(2), H = A(3);
    if(line){ fb_line(fb, X, Y, X + W - 1, Y, c); fb_line(fb, X, Y + H - 1, X + W - 1, Y + H - 1, c); fb_line(fb, X, Y, X, Y + H - 1, c); fb_line(fb, X + W - 1, Y, X + W - 1, Y + H - 1, c); }
    else fb_rect(fb, X, Y, W, H, c);
  } else if(!strcmp(p, "circle")) fb_circle(fb, A(0), A(1), A(2), c, !line);
  else if(!strcmp(p, "line")) fb_line(fb, A(0), A(1), A(2), A(3), c);
  else if(!strcmp(p, "get")){
    Col g = fb_get(fb, A(0), A(1)); const char *to = og(x, "into"); if(!to || !shas(T->cur, to)) lerr("Undeclared variable: %s", to ? to : "(null)");
    Val l = Vl(); lpush(LP(l), Vn(g.r)); lpush(LP(l), Vn(g.g)); lpush(LP(l), Vn(g.b)); ssetv(T->cur, to, l);
  } else if(!strcmp(p, "text")){
    const char *tq = NULL; for(int i = 0; i < x->q.n; i++) if(!strncasecmp(x->q.v[i], "text;", 5)){ tq = x->q.v[i]; break; }
    const char *sz = og(x, "size"); ll sc = 1; if(sz && *sz){ sc = (ll)nearbyint(evd(sz) / 8); if(sc < 1) sc = 1; }
    char *tx = tq ? fm(tq + 5) : xs(""); fb_text(fb, A(0), A(1), tx, c, sc); free(tx);
  } else if(!strcmp(p, "blit")){
    const char *sn = og(x, "src"); if(!sn) lerr("Screen:Blit needs Src");
    FB *sr = !strcmp(sn, "screen") ? S.fb : surf_get(sn); if(!sr) lerr("Surface: not found: %s", sn);
    const char *bw = og(x, "w"), *bh = og(x, "h"); fb_blit(fb, sr, A(0), A(1), bw ? evi(bw) : -1, bh ? evi(bh) : -1);
  }
  for(int i = 0; i < na; i++) vdrop(a[i]);
#undef A
}


/* ================================================================ window (browser view): HTTP server + events */
static pthread_mutex_t WM = PTHREAD_MUTEX_INITIALIZER;   /* protects front buffer, UI state and the event queue */
static struct { Ev q[256]; int h, t; } EQ;
static sock_t WLS = SOCK_BAD;
static pthread_cond_t EQC = PTHREAD_COND_INITIALIZER;   /* v2.1: wakes the event thread at once */
static void eq_push(const Ev *e){
  pthread_mutex_lock(&WM);
  if(e->kind == EV_MOUSE && !strcasecmp(e->sub, "move") && EQ.h != EQ.t){
    Ev *l = &EQ.q[(EQ.t + 255) % 256]; if(l->kind == EV_MOUSE && !strcasecmp(l->sub, "move")){ *l = *e; pthread_mutex_unlock(&WM); return; }
  }
  int n = (EQ.t + 1) % 256; if(n != EQ.h){ EQ.q[EQ.t] = *e; EQ.t = n; pthread_cond_signal(&EQC); } else free(e->big); pthread_mutex_unlock(&WM); }
/* the event thread sleeps here (without the GIL) until an event arrives or 3 ms pass */
static void ev_wait(void){
  pthread_mutex_unlock(&GIL);
  pthread_mutex_lock(&WM);
  if(EQ.h == EQ.t){ struct timeval tv; gettimeofday(&tv, NULL); struct timespec ts; ts.tv_sec = tv.tv_sec; ts.tv_nsec = tv.tv_usec * 1000L + 3000000L; if(ts.tv_nsec >= 1000000000L){ ts.tv_sec++; ts.tv_nsec -= 1000000000L; } pthread_cond_timedwait(&EQC, &WM, &ts); }
  pthread_mutex_unlock(&WM);
  gil_lock();
}
static void push_edge(int n, int v){ Ev e; memset(&e, 0, sizeof e); e.kind = EV_PIN; snprintf(e.id, sizeof e.id, "%d", n); snprintf(e.sub, sizeof e.sub, "%s", v ? "rising" : "falling"); e.mx = now(); eq_push(&e); }
static int eq_pop(Ev *e){ int r = 0; pthread_mutex_lock(&WM); if(EQ.h != EQ.t){ *e = EQ.q[EQ.h]; EQ.h = (EQ.h + 1) % 256; r = 1; } pthread_mutex_unlock(&WM); return r; }

static void present(void){
  if(!S.win.on || !S.fb) return;
  size_t n = (size_t)S.fb->w * S.fb->h * 3;
  pthread_mutex_lock(&WM);
  if(S.win.fw != S.fb->w || S.win.fh != S.fb->h || !S.win.fd){ S.win.fd = xr(S.win.fd, n); S.win.fw = S.fb->w; S.win.fh = S.fb->h; }
  memcpy(S.win.fd, S.fb->d, n); S.win.fver++; S.win.lastp = now();
  pthread_mutex_unlock(&WM);
}
static void present_maybe(void){ if(S.win.on && now() - S.win.lastp > 0.1) present(); }
static void win_sound(double f, double ms){
  if(!S.win.on) return;
  pthread_mutex_lock(&WM);
  size_t l = strlen(S.win.snd);
  if(l < 200) snprintf(S.win.snd + l, sizeof S.win.snd - l, "%s%d,%d", l ? ";" : "", (int)f, (int)ms);
  pthread_mutex_unlock(&WM);
}

static const char PAGE_HTML[] =
"<!doctype html>\n"
"<html><head><meta charset=\"utf-8\"><title>Logl</title>\n"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
"<style>\n"
":root{--bg:#10151c;--fg:#e6edf3;--mut:#8b98a5;--acc:#4ade80;--pnl:#18202a;--bd:#2a3644}\n"
":root.light{--bg:#f4f6f8;--fg:#1b232c;--mut:#5b6875;--acc:#16a34a;--pnl:#ffffff;--bd:#cfd8e0}\n"
"html,body{margin:0;height:100%}\n"
"body{display:flex;flex-direction:column;background:var(--bg);color:var(--fg);font:14px system-ui,Segoe UI,sans-serif}\n"
"#bar{display:flex;align-items:center;gap:10px;padding:6px 10px;background:var(--pnl);border-bottom:1px solid var(--bd)}\n"
"#ttl{flex:1;font-weight:600}\n"
"button{font:inherit;color:var(--fg);background:var(--pnl);border:1px solid var(--bd);border-radius:6px;padding:5px 12px;cursor:pointer}\n"
"button:hover{border-color:var(--acc)}\n"
"button:disabled{opacity:.5;cursor:default}\n"
"#start{background:var(--acc);color:#101820;border-color:var(--acc);font-weight:600}\n"
"#ui{padding:10px;display:flex;flex-wrap:wrap;gap:10px;align-items:center}\n"
"#ui:empty{display:none}\n"
".row{display:flex;gap:10px;align-items:center;flex-wrap:wrap}\n"
"label{display:flex;gap:8px;align-items:center}\n"
"input[type=text],select{font:inherit;color:var(--fg);background:var(--pnl);border:1px solid var(--bd);border-radius:6px;padding:4px 8px}\n"
"#stage{flex:1;display:flex;align-items:center;justify-content:center;min-height:0;overflow:hidden}\n"
"canvas{image-rendering:pixelated;background:#000;display:none;touch-action:none;outline:none}\n"
"#ui{max-height:72vh;overflow:auto}\n"
"select.lst{min-width:12em}\n"
".lstl{align-items:flex-start}\n"
"progress{width:12em}\n"
".ttl2{flex-basis:100%;font-size:1.15em;font-weight:700}\n"
".sep{flex-basis:100%;height:1px;background:var(--bd)}\n"
".brk{flex-basis:100%;height:0}\n"
".ed{flex:1 1 100%;display:flex;flex-direction:column;min-width:0;max-width:100%}\n"
".edcap{font-weight:600;margin-bottom:4px;color:var(--mut)}\n"
".edbox{display:flex;height:25em;border:1px solid var(--bd);border-radius:6px;background:var(--pnl);overflow:hidden;font:13px/1.5 ui-monospace,Consolas,Menlo,monospace}\n"
".gut{margin:0;padding:8px 8px 30px 10px;text-align:right;color:var(--mut);background:rgba(127,127,127,.08);overflow:hidden;user-select:none;min-width:3ch;font:inherit}\n"
".edwr{position:relative;flex:1;min-width:0}\n"
".edwr textarea,.edwr .hl{position:absolute;inset:0;margin:0;padding:8px 8px 30px 8px;border:0;font:inherit;white-space:pre;tab-size:4;box-sizing:border-box;width:100%;height:100%}\n"
".edwr textarea{resize:none;outline:none;background:transparent;color:var(--fg);z-index:1;overflow:auto}\n"
".edwr .hl{overflow:hidden;pointer-events:none;color:var(--fg);display:none}\n"
".syn .hl{display:block}\n"
".syn textarea{color:transparent;caret-color:var(--fg)}\n"
".tc{color:#6a9955}.ts{color:#d19a66}.th{color:#c678dd}.tk{color:#4ade80;font-weight:600}.tn{color:#56b6c2}.tp{color:var(--mut)}\n"
":root.light .tk{color:#15803d}\n"
"</style></head>\n"
"<body>\n"
"<div id=\"bar\"><span id=\"ttl\">Logl</span><button id=\"start\">START</button></div>\n"
"<div id=\"ui\"></div>\n"
"<div id=\"stage\"><canvas id=\"cv\" tabindex=\"0\"></canvas></div>\n"
"<script>\n"
"const K='%%TOKEN%%';\n"
"const $=id=>document.getElementById(id);\n"
"const sleep=ms=>new Promise(r=>setTimeout(r,ms));\n"
"const cv=$('cv'),cx=cv.getContext('2d');\n"
"let img=null,fw=0,fh=0,fv=0,uv=0;\n"
"\n"
"/* ---- events to the interpreter (batched, strictly ordered) ---- */\n"
"let evq=[],busy=false;\n"
"function send(ev){\n"
"  if(ev[0]==='c'&&ev[1]==='move'){\n"
"    for(let i=evq.length-1;i>=0;i--){ if(evq[i][0]==='c'&&evq[i][1]==='move'){evq.splice(i,1);break;} }\n"
"  }\n"
"  evq.push(ev); pump();\n"
"}\n"
"async function pump(){\n"
"  if(busy||!evq.length)return;\n"
"  busy=true;\n"
"  const b=evq.splice(0).map(e=>e.map(x=>encodeURIComponent(x)).join(',')).join(';');\n"
"  try{await fetch('/ev?k='+K+'&b='+b);}catch(e){}\n"
"  busy=false; pump();\n"
"}\n"
"\n"
"/* ---- canvas ---- */\n"
"function fit(){\n"
"  if(!fw)return;\n"
"  const st=$('stage'),aw=st.clientWidth,ah=st.clientHeight;\n"
"  let s=Math.min(aw/fw,ah/fh); if(s>=1)s=Math.floor(s);\n"
"  cv.style.width=Math.floor(fw*s)+'px'; cv.style.height=Math.floor(fh*s)+'px';\n"
"}\n"
"addEventListener('resize',fit);\n"
"function draw(b,w,h){\n"
"  if(w!==fw||h!==fh){fw=w;fh=h;cv.width=w;cv.height=h;img=cx.createImageData(w,h);cv.style.display='block';fit();}\n"
"  const d=img.data;\n"
"  for(let i=0,j=0,n=w*h*3;i<n;i+=3,j+=4){d[j]=b[i];d[j+1]=b[i+1];d[j+2]=b[i+2];d[j+3]=255;}\n"
"  cx.putImageData(img,0,0);\n"
"}\n"
"function pos(e){\n"
"  const r=cv.getBoundingClientRect();\n"
"  return [Math.floor((e.clientX-r.left)*fw/r.width),Math.floor((e.clientY-r.top)*fh/r.height)];\n"
"}\n"
"cv.addEventListener('pointermove',e=>{const p=pos(e);send(['c','move',p[0],p[1],e.buttons]);});\n"
"cv.addEventListener('pointerdown',e=>{\n"
"  cv.focus(); try{cv.setPointerCapture(e.pointerId);}catch(_){}\n"
"  const p=pos(e); send(['c','down',p[0],p[1],e.button]); e.preventDefault();\n"
"});\n"
"cv.addEventListener('pointerup',e=>{\n"
"  const p=pos(e); send(['c','up',p[0],p[1],e.button]);\n"
"});\n"
"\n"
"/* ---- keyboard ---- */\n"
"function typing(){const a=document.activeElement;return a&&(a.tagName==='INPUT'||a.tagName==='SELECT'||a.tagName==='TEXTAREA');}\n"
"addEventListener('keydown',e=>{\n"
"  if(typing())return;\n"
"  send(['k','down',e.key]);\n"
"  if(e.key.indexOf('Arrow')===0||e.key===' ')e.preventDefault();\n"
"});\n"
"addEventListener('keyup',e=>{ if(typing())return; send(['k','up',e.key]); });\n"
"$('start').onclick=()=>{send(['s','press']);$('start').blur();};\n"
"addEventListener('pagehide',()=>{try{navigator.sendBeacon('/bye?k='+K);}catch(e){}});\n"
"\n"
"/* ---- sound ---- */\n"
"let ac=null;\n"
"function unlock(){\n"
"  if(!ac){try{ac=new (window.AudioContext||window.webkitAudioContext)();}catch(e){}}\n"
"  if(ac&&ac.state==='suspended')ac.resume();\n"
"}\n"
"addEventListener('pointerdown',unlock);addEventListener('keydown',unlock);\n"
"function snd(s){\n"
"  unlock(); if(!ac)return;\n"
"  s.split(';').forEach(p=>{\n"
"    const a=p.split(',').map(Number); if(!a[0]||!a[1])return;\n"
"    const o=ac.createOscillator(),g=ac.createGain();\n"
"    o.type='square';o.frequency.value=a[0];g.gain.value=0.04;\n"
"    o.connect(g);g.connect(ac.destination);o.start();o.stop(ac.currentTime+a[1]/1000);\n"
"  });\n"
"}\n"
"\n"
"/* ---- widgets (UIVisuals v2: Button, Label, Slider, Check, TextBox, TextArea, Dropdown, List, Progress, Title, Separator, Break) ---- */\n"
"let nodes={},structKey='',revs={};\n"
"const esc=s=>s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');\n"
"const el=(t,c)=>{const e=document.createElement(t);if(c)e.className=c;return e;};\n"
"function hilite(t){\n"
"  return t.split('\\n').map(l=>{\n"
"    const re=/(\\/\\/.*$)|(\"(?:[^\"\\\\]|\\\\.)*\"?)|(^\\s*<[^>]*>)|(^\\s*(?:#(?:\\+\\+|\\+|-)\\s*)?[A-Za-z_][\\w:]*)|(\\b\\d+(?:\\.\\d+)?\\b)|([{}()])/g;\n"
"    let o='',i=0,m;\n"
"    while((m=re.exec(l))){\n"
"      if(m[0]===''){re.lastIndex++;continue;}\n"
"      o+=esc(l.slice(i,m.index));\n"
"      const c=m[1]?'c':m[2]?'s':m[3]?'h':m[4]?'k':m[5]?'n':'p';\n"
"      o+='<span class=\"t'+c+'\">'+esc(m[0])+'</span>'; i=m.index+m[0].length;\n"
"    }\n"
"    return o+esc(l.slice(i));\n"
"  }).join('\\n');\n"
"}\n"
"let putq=Promise.resolve();\n"
"function putText(id,v){putq=putq.then(()=>fetch('/put?k='+K+'&id='+encodeURIComponent(id),{method:'POST',body:v}).catch(()=>{}));return putq;}\n"
"const lineStart=(v,s)=>s?v.lastIndexOf('\\n',s-1)+1:0;\n"
"function mkEditor(id){\n"
"  const root=el('div','ed'),cap=el('div','edcap'),box=el('div','edbox'),gut=el('pre','gut'),wr=el('div','edwr'),hl=el('pre','hl'),ta=el('textarea');\n"
"  ta.spellcheck=false; ta.wrap='off'; wr.append(hl,ta); box.append(gut,wr); root.append(cap,box);\n"
"  let tm=null,ct=null,syn='';\n"
"  const sync=()=>{hl.scrollTop=ta.scrollTop;hl.scrollLeft=ta.scrollLeft;gut.scrollTop=ta.scrollTop;};\n"
"  const refresh=()=>{const t=ta.value;let g='';const n=t.split('\\n').length;for(let i=1;i<=n;i++)g+=i+'\\n';gut.textContent=g;hl.innerHTML=(syn?hilite(t):esc(t))+'\\n';sync();};\n"
"  const flush=()=>{clearTimeout(tm);return putText(id,ta.value);};\n"
"  const cursor=()=>{const v=ta.value,p=ta.selectionStart;send(['u','cursor',id,(v.slice(0,p).split('\\n').length)+','+(p-lineStart(v,p)+1)+','+ta.selectionStart+','+ta.selectionEnd]);};\n"
"  const typed=()=>ta.dispatchEvent(new Event('input'));\n"
"  ta.addEventListener('input',()=>{refresh();clearTimeout(tm);tm=setTimeout(flush,250);});\n"
"  ta.addEventListener('scroll',sync);\n"
"  ta.addEventListener('keyup',()=>{clearTimeout(ct);ct=setTimeout(cursor,120);});\n"
"  ta.addEventListener('click',cursor);\n"
"  ta.addEventListener('keydown',e=>{\n"
"    const k=e.key, mod=(e.ctrlKey||e.metaKey)&&!e.altKey;\n"
"    if((mod&&/^[sonfrSONFR]$/.test(k))||k==='F5'){\n"
"      e.preventDefault(); const nm=k==='F5'?'F5':'Ctrl+'+k.toUpperCase();\n"
"      flush().then(()=>send(['k','down',nm])); return;\n"
"    }\n"
"    if(k==='Tab'){\n"
"      e.preventDefault(); const v=ta.value,s=ta.selectionStart,en=ta.selectionEnd;\n"
"      if(s===en&&!e.shiftKey){ta.setRangeText('    ',s,en,'end');}\n"
"      else{\n"
"        const ls=lineStart(v,s),out=v.slice(ls,en).split('\\n').map(l=>e.shiftKey?l.replace(/^( {1,4}|\\t)/,''):'    '+l).join('\\n');\n"
"        ta.setRangeText(out,ls,en,'select');\n"
"      }\n"
"      typed();\n"
"    }else if(k==='Enter'&&!e.shiftKey&&!e.ctrlKey&&!e.metaKey){\n"
"      const v=ta.value,s=ta.selectionStart,cur=v.slice(lineStart(v,s),s),ind=cur.match(/^\\s*/)[0],extra=/\\{\\s*$/.test(cur)?'    ':'';\n"
"      e.preventDefault(); ta.setRangeText('\\n'+ind+extra,s,ta.selectionEnd,'end'); typed();\n"
"    }\n"
"  });\n"
"  const gotoLine=n=>{\n"
"    const ls=ta.value.split('\\n'); n=Math.max(1,Math.min(n,ls.length)); let off=0; for(let i=0;i<n-1;i++)off+=ls[i].length+1;\n"
"    ta.focus(); ta.setSelectionRange(off,off+ls[n-1].length);\n"
"    const lh=parseFloat(getComputedStyle(ta).lineHeight)||19; ta.scrollTop=Math.max(0,(n-1)*lh-ta.clientHeight/2); sync(); cursor();\n"
"  };\n"
"  const set=w=>{\n"
"    cap.textContent=w.text; cap.style.display=w.text?'block':'none'; syn=w.syn||''; box.classList.toggle('syn',!!syn);\n"
"    box.style.height=((w.rows||16)*1.5+1.2)+'em';\n"
"    if(w.cols){root.style.flex='0 0 auto';root.style.width=(w.cols+6)+'ch';}\n"
"    if(ta.value!==w.val)ta.value=w.val; refresh(); if(w.goto>0)gotoLine(w.goto);\n"
"  };\n"
"  return {root,set};\n"
"}\n"
"function mk(w){\n"
"  const id=w.id; let root,set;\n"
"  if(w.t==='label'){root=el('span');set=w=>{root.textContent=w.text;};}\n"
"  else if(w.t==='title'){root=el('div','ttl2');set=w=>{root.textContent=w.text;};}\n"
"  else if(w.t==='separator'){root=el('div','sep');set=()=>{};}\n"
"  else if(w.t==='break'){root=el('div','brk');set=()=>{};}\n"
"  else if(w.t==='button'){root=el('button');set=w=>{root.textContent=w.text;};root.onclick=()=>send(['u','press',id,'']);}\n"
"  else if(w.t==='progress'){root=el('label');const s=el('span'),p=el('progress');root.append(s,p);set=w=>{s.textContent=w.text;p.max=w.max-w.min;p.value=w.val-w.min;};}\n"
"  else if(w.t==='dropdown'||w.t==='list'){\n"
"    root=el('label');const s=el('span'),sel=el('select');\n"
"    if(w.t==='list'){sel.size=Math.max(2,w.rows||8);sel.className='lst';root.className='lstl';}\n"
"    root.append(s,sel);sel.onchange=()=>send(['u','input',id,sel.value]);\n"
"    set=w=>{s.textContent=w.text;const o=w.opts?w.opts.split('|'):[];\n"
"      sel.replaceChildren(...o.map(t=>{const e=el('option');e.textContent=t;e.value=t;return e;}));sel.value=w.val;};\n"
"  }\n"
"  else if(w.t==='textarea'){return mkEditor(id);}\n"
"  else{\n"
"    root=el('label');const sp=el('span'),i=el('input');root.append(sp,i);\n"
"    if(w.t==='slider'){\n"
"      i.type='range';i.oninput=()=>send(['u','input',id,i.value]);\n"
"      set=w=>{sp.textContent=w.text;i.min=w.min;i.max=w.max;i.value=w.val;};\n"
"    }else if(w.t==='check'){\n"
"      i.type='checkbox';i.oninput=()=>send(['u','input',id,i.checked?'1':'0']);\n"
"      set=w=>{sp.textContent=w.text;i.checked=w.val==='1';};\n"
"    }else{\n"
"      i.type='text';i.oninput=()=>send(['u','input',id,i.value]);\n"
"      set=w=>{sp.textContent=w.text;i.value=w.val;};\n"
"    }\n"
"  }\n"
"  return {root,set};\n"
"}\n"
"function applyUI(j){\n"
"  const sk=j.w.map(w=>w.id+':'+w.t).join('|'),ui=$('ui');\n"
"  if(sk!==structKey){\n"
"    structKey=sk; ui.replaceChildren(); nodes={}; revs={};\n"
"    for(const w of j.w){const n=mk(w);nodes[w.id]=n;ui.appendChild(n.root);}\n"
"  }\n"
"  for(const w of j.w){\n"
"    const n=nodes[w.id]; if(!n)continue;\n"
"    if(revs[w.id]!==w.rev){revs[w.id]=w.rev;n.set(w);}\n"
"  }\n"
"}\n"
"/* ---- long-poll loops ---- */\n"
"async function frames(){\n"
"  for(;;){\n"
"    try{\n"
"      const r=await fetch('/frame?k='+K+'&v='+fv);\n"
"      if(r.status===200){\n"
"        const w=+r.headers.get('X-W'),h=+r.headers.get('X-H'); fv=+r.headers.get('X-V');\n"
"        const s=r.headers.get('X-Sound'),buf=new Uint8Array(await r.arrayBuffer());\n"
"        if(w&&h&&buf.length>=w*h*3)draw(buf,w,h);\n"
"        if(s)snd(s);\n"
"      }else if(r.status!==204){await sleep(500);}\n"
"    }catch(e){await sleep(500);}\n"
"  }\n"
"}\n"
"async function uiloop(){\n"
"  for(;;){\n"
"    try{\n"
"      const r=await fetch('/ui?k='+K+'&v='+uv);\n"
"      if(r.status===200){const j=await r.json();uv=j.v;applyUI(j);}\n"
"      else if(r.status!==204){await sleep(500);}\n"
"    }catch(e){await sleep(500);}\n"
"  }\n"
"}\n"
"frames(); uiloop();\n"
"</script>\n"
"</body></html>\n"
"\n"
;

static int sock_send(sock_t s, const char *d, size_t n){
  while(n){ int k = (int)send(s, d, (int)n, 0); if(k <= 0) return -1; d += k; n -= (size_t)k; }
  return 0;
}
static void http_reply(sock_t s, int code, const char *ctype, const char *extra, const void *body, size_t n){
  const char *st = code == 200 ? "OK" : code == 204 ? "No Content" : code == 403 ? "Forbidden" : "Not Found";
  char h[900]; int l = snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n%s\r\n",
                                code, st, ctype, (unsigned long)n, extra ? extra : "");
  sock_send(s, h, (size_t)l); if(n) sock_send(s, (const char *)body, n);
}
static int hexv(int c){ return isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10); }
static void pdec(char *s){
  char *o = s;
  for(; *s; s++){
    if(*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])){ *o++ = (char)(hexv((unsigned char)s[1]) * 16 + hexv((unsigned char)s[2])); s += 2; }
    else *o++ = *s;
  }
  *o = 0;
}
static int qget(const char *q, const char *k, char *out_, size_t sz){
  size_t kl = strlen(k);
  for(const char *p = q; p && *p; ){
    if(!strncmp(p, k, kl) && p[kl] == '='){ p += kl + 1; size_t n = strcspn(p, "&"); if(n >= sz) n = sz - 1; memcpy(out_, p, n); out_[n] = 0; return 1; }
    p = strchr(p, '&'); if(p) p++;
  }
  return 0;
}
static int ui_user(const char *id, const char *val, const char *sub);
static void ui_var(const char *id, const char *val);
static void ui_json(Buf *b);
static void ui_put(const char *id, const char *body, size_t len);
static void ui_cursor(const char *id, const char *val);
static long hdr_clen(const char *h){
  for(const char *p = h; *p; ){
    if(!strncasecmp(p, "content-length:", 15)) return atol(p + 15);
    const char *e = strstr(p, "\r\n"); if(!e) break; p = e + 2;
  }
  return 0;
}
static void win_events(char *b){
  while(b && *b){
    char *e = strchr(b, ';'); if(e) *e = 0;
    char *f[6]; int nf = 0; char *p = b;
    while(nf < 6){ f[nf++] = p; char *c = strchr(p, ','); if(!c) break; *c = 0; p = c + 1; }
    for(int i = 0; i < nf; i++) pdec(f[i]);
    Ev ev; memset(&ev, 0, sizeof ev);
    if(nf >= 2 && f[0][0]){
      char tp = f[0][0];
      snprintf(ev.sub, sizeof ev.sub, "%s", f[1]);
      if(tp == 'k' && nf >= 3){ ev.kind = EV_KEY; snprintf(ev.key, sizeof ev.key, "%s", f[2]); eq_push(&ev); }
      else if(tp == 'c' && nf >= 4){
        ev.mx = atof(f[2]); ev.my = atof(f[3]); ev.btn = nf >= 5 ? atoi(f[4]) : 0;
        if(!strcmp(ev.sub, "down")){ Ev cv_ = ev; cv_.kind = EV_CANVAS; eq_push(&cv_); }   /* Canvas fires on pointer down */
        ev.kind = EV_MOUSE; eq_push(&ev);
      }
      else if(tp == 's'){ ev.kind = EV_START; eq_push(&ev); }
      else if(tp == 'u' && nf >= 3 && !strcmp(ev.sub, "cursor")){ ui_cursor(f[2], nf >= 4 ? f[3] : ""); }
      else if(tp == 'u' && nf >= 3){
        ev.kind = EV_UI; snprintf(ev.id, sizeof ev.id, "%s", f[2]); if(nf >= 4) snprintf(ev.val, sizeof ev.val, "%s", f[3]);
        ev.isnum = ui_user(ev.id, ev.val, ev.sub); eq_push(&ev);
      }
    }
    b = e ? e + 1 : NULL;
  }
}
static void *srv_conn(void *a){
  sock_t s = *(sock_t *)a; free(a);
  char *rq = xm(16384); int n = 0;
  while(n < 16383){ int k = (int)recv(s, rq + n, 16383 - n, 0); if(k <= 0) break; n += k; rq[n] = 0; if(strstr(rq, "\r\n\r\n")) break; }
  rq[n] = 0;
  if(strncmp(rq, "GET ", 4) && strncmp(rq, "POST ", 5)){ http_reply(s, 404, "text/plain", NULL, "not found", 9); goto done; }
  { char *tg = strchr(rq, ' ') + 1; char *e = strchr(tg, ' '); if(e) *e = 0; char *hdr = e ? e + 1 : tg;
    char *q = strchr(tg, '?'); if(q) *q++ = 0; else q = tg + strlen(tg);
    char k[64] = "";
    if(!qget(q, "k", k, sizeof k) || strcmp(k, S.win.token)){ http_reply(s, 403, "text/plain", NULL, "forbidden", 9); goto done; }
    S.win.last = now(); S.win.seen = 1;
    if(!strcmp(tg, "/")){
      const char *m = strstr(PAGE_HTML, "%%TOKEN%%"); size_t pl = strlen(PAGE_HTML);
      Buf b = {0}; bcat(&b, PAGE_HTML, (int)(m - PAGE_HTML)); bs(&b, S.win.token); bcat(&b, m + 9, (int)(pl - (size_t)(m - PAGE_HTML) - 9));
      http_reply(s, 200, "text/html; charset=utf-8", NULL, b.s, (size_t)b.n); free(b.s);
    } else if(!strcmp(tg, "/frame")){
      char vs[32] = "0"; qget(q, "v", vs, sizeof vs); unsigned v = (unsigned)strtoul(vs, NULL, 10);
      double end = now() + 1.0;
      for(;;){
        pthread_mutex_lock(&WM);
        int fresh = S.win.fd && S.win.fver != v;
        if(fresh || S.win.snd[0]){
          char sx[300]; sx[0] = 0; if(S.win.snd[0]){ snprintf(sx, sizeof sx, "X-Sound: %s\r\n", S.win.snd); S.win.snd[0] = 0; }
          size_t bn = fresh ? (size_t)S.win.fw * S.win.fh * 3 : 0; unsigned char *cp = NULL;
          if(fresh){ cp = xm(bn); memcpy(cp, S.win.fd, bn); }
          char hx[420]; snprintf(hx, sizeof hx, "X-V: %u\r\nX-W: %d\r\nX-H: %d\r\n%s", S.win.fver, fresh ? S.win.fw : 0, fresh ? S.win.fh : 0, sx);
          pthread_mutex_unlock(&WM);
          http_reply(s, 200, "application/octet-stream", hx, cp, bn); free(cp); break;
        }
        pthread_mutex_unlock(&WM);
        if(now() >= end || S.win.closed){ http_reply(s, 204, "text/plain", NULL, NULL, 0); break; }
        usleep(4000);
      }
    } else if(!strcmp(tg, "/ui")){
      char vs[32] = "0"; qget(q, "v", vs, sizeof vs); unsigned v = (unsigned)strtoul(vs, NULL, 10);
      double end = now() + 1.0;
      for(;;){
        pthread_mutex_lock(&WM);
        if(S.win.uver != v){ Buf b = {0}; ui_json(&b); pthread_mutex_unlock(&WM); http_reply(s, 200, "application/json; charset=utf-8", NULL, b.s, (size_t)b.n); free(b.s); break; }
        pthread_mutex_unlock(&WM);
        if(now() >= end || S.win.closed){ http_reply(s, 204, "text/plain", NULL, NULL, 0); break; }
        usleep(8000);
      }
    } else if(!strcmp(tg, "/ev")){
      size_t ql = strlen(q) + 1; char *bb = xm(ql);
      if(qget(q, "b", bb, ql)) win_events(bb);
      free(bb); http_reply(s, 204, "text/plain", NULL, NULL, 0);
    } else if(!strcmp(tg, "/put")){            /* POST: big text of a TextArea (up to 8 MB) */
      char pid[64] = ""; qget(q, "id", pid, sizeof pid); pdec(pid);
      long cl = hdr_clen(hdr); if(cl < 0) cl = 0; if(cl > 8 * 1024 * 1024) cl = 8 * 1024 * 1024;
      char *body = xm((size_t)cl + 1); size_t have = 0; char *hb = strstr(hdr, "\r\n\r\n");
      if(hb){ hb += 4; size_t av = (size_t)(rq + n - hb); if(av > (size_t)cl) av = (size_t)cl; memcpy(body, hb, av); have = av; }
      while(have < (size_t)cl){ int k = (int)recv(s, body + have, (size_t)cl - have, 0); if(k <= 0) break; have += (size_t)k; }
      body[have] = 0; ui_put(pid, body, have); free(body); http_reply(s, 204, "text/plain", NULL, NULL, 0);
    } else if(!strcmp(tg, "/bye")){
      S.win.bye = now(); http_reply(s, 204, "text/plain", NULL, NULL, 0);
    } else http_reply(s, 404, "text/plain", NULL, "not found", 9);
  }
done:
  sclose(s); free(rq); return NULL;
}
static void *srv_accept(void *a_){
  (void)a_;
  for(;;){
    sock_t c = accept(WLS, NULL, NULL);
    if(c == SOCK_BAD){ if(S.win.closed) break; usleep(10000); continue; }
    sock_t *p = xm(sizeof *p); *p = c;
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20);
    if(pthread_create(&th, &at, srv_conn, p)){ sclose(c); free(p); }
  }
  return NULL;
}
/* the program stops when the browser tab is closed */
static void *win_watch(void *a_){
  (void)a_;
  while(!S.win.closed){
    usleep(300000);
    double t = now();
    if(S.win.seen && ((t - S.win.last > 10.0) || (S.win.bye > 0 && t - S.win.bye > 2.0 && S.win.last < S.win.bye))){ S.win.closed = 1; S.stop = 1; }
  }
  return NULL;
}

/* ---- events: run the On: handlers ---- */
static int evmatch(EvH *h, const Ev *e){
  if(h->kind != e->kind) return 0;
  if(e->kind == EV_KEY){ int up = !strcasecmp(h->sub, "up"); return up ? !strcasecmp(e->sub, "up") : !strcasecmp(e->sub, "down"); }
  if(e->kind == EV_MOUSE) return !strcasecmp(h->sub[0] ? h->sub : "move", e->sub);
  if(e->kind == EV_UI) return !strcasecmp(h->id, e->id);
  if(e->kind == EV_NET) return !strcmp(h->sub, e->sub);
  if(e->kind == EV_PIN) return !strcmp(h->id, e->id) && (!strcmp(h->sub, "change") || !strcmp(h->sub, e->sub));
  return 1;
}
static void setg(const char *n, Val v){ Val *p = dget(S.root->v, n); if(p){ vdrop(*p); *p = v; } else dset(S.root->v, n, v); }
static void fire_ev(const Ev *e){
#ifdef LG_LATENCY
  if(e->kind == EV_PIN) fprintf(stderr, "LAT %.1f\n", (now() - e->mx) * 1e6);   /* microseconds from the edge to the handler (measurement build only) */
#endif
  if(e->kind == EV_CANVAS || e->kind == EV_MOUSE){
    setg("mx", Vn(e->mx)); setg("my", Vn(e->my));
    if(e->kind == EV_MOUSE && strcasecmp(e->sub, "move")) setg("mb", Vn(!strcasecmp(e->sub, "down") ? (e->btn == 2 ? 2 : 1) : 0));
  }
  if(e->kind == EV_KEY){
    setg("key", Vs(e->key)); Val *kd = dget(S.root->v, "keys");
    if(kd && kd->t == T_DICT){ if(!strcasecmp(e->sub, "down")) dset(DP(*kd), e->key, Vn(1)); else dremove(DP(*kd), e->key); }
  }
  if(e->kind == EV_UI) ui_var(e->id, e->val);
  if(e->kind == EV_NET){
    if(!strcmp(e->sub, "connection")){ setg("net_id", Vs(e->key)); setg("net_listener", Vs(e->id)); }
    else setg("net_id", Vs(e->id));
    if(!strcmp(e->sub, "data") || !strcmp(e->sub, "udp")){ setg("net_data", Vsn(e->big ? e->big : "", e->blen)); setg("net_from", Vs(e->key)); }
    if(!strcmp(e->sub, "wsopen")) setg("req_path", Vsn(e->big ? e->big : "", e->blen));
    if(!strcmp(e->sub, "wsmsg")) setg("net_data", Vsn(e->big ? e->big : "", e->blen));
    if(!strcmp(e->sub, "message")){   /* big = topic \n payload */
      const char *p = e->big ? e->big : ""; const char *nl = strchr(p, '\n'); int tl = nl ? (int)(nl - p) : e->blen;
      setg("mqtt_topic", Vsn(p, tl)); setg("mqtt_msg", Vsn(nl ? nl + 1 : "", nl ? e->blen - tl - 1 : 0));
    }
    if(!strcmp(e->sub, "request")){
      const char *p = e->big ? e->big : ""; const char *l1 = strchr(p, '\n'), *l2 = l1 ? strchr(l1 + 1, '\n') : NULL, *l3 = l2 ? strchr(l2 + 1, '\n') : NULL;
      if(l1 && l2 && l3){ setg("req_method", Vsn(p, (int)(l1 - p))); setg("req_path", Vsn(l1 + 1, (int)(l2 - l1 - 1))); setg("req_query", Vsn(l2 + 1, (int)(l3 - l2 - 1))); setg("req_body", Vsn(l3 + 1, e->blen - (int)(l3 + 1 - p))); }
      snprintf(cur_resp, sizeof cur_resp, "%.39s", e->id);
    }
  }
  for(int i = 0; i < S.nevh; i++){
    EvH *h = &S.evh[i]; if(!evmatch(h, e)) continue;
    Scope *volatile loc = scope_new(h->sc);
    jmp_buf jb, *old = T->jb; T->jb = &jb;
    if(!setjmp(jb)){ T->cur = loc; ex(h->body, loc); }
    else { char m[1100]; snprintf(m, sizeof m, "[On] ERROR %s", T->err); out(m); T->depth = 0; }
    T->jb = old; scope_unref(loc);
  }
  if(e->kind == EV_NET && !strcmp(e->sub, "request")) net_req_done(e->id);   /* unanswered request -> 204 */
  free(e->big);
}
static void *ev_main(void *a_){
  (void)a_; gil_lock();   /* gil_lock (not a plain lock): announces that a thread is waiting, so a busy main program yields */
  Th th; memset(&th, 0, sizeof th); th.retv = Vu(); T = &th; jmp_buf jb; th.jb = &jb; nthreads++;
  while(!S.stop){ Ev e; if(eq_pop(&e)) fire_ev(&e); else ev_wait(); }
  nthreads--; pthread_mutex_unlock(&GIL); return NULL;
}
/* bare On:Key (no window): one line typed in the terminal = one key press */
static void *key_main(void *a_){
  (void)a_; pthread_mutex_lock(&GIL);
  Th th; memset(&th, 0, sizeof th); th.retv = Vu(); T = &th; jmp_buf jb; th.jb = &jb; nthreads++;
  while(!S.stop){
    char *line = readline_nogil(); if(!line) break;
    Val *keys = dget(S.root->v, "keys"); if(keys && keys->t == T_DICT) dset(DP(*keys), "last", Vs(line));
    Ev e; memset(&e, 0, sizeof e); e.kind = EV_KEY; snprintf(e.sub, sizeof e.sub, "down"); snprintf(e.key, sizeof e.key, "%s", line);
    fire_ev(&e); { Val *kd = dget(S.root->v, "keys"); if(kd && kd->t == T_DICT) dremove(DP(*kd), e.key); } free(line);
  }
  S.nstdin = 0; nthreads--; pthread_mutex_unlock(&GIL); return NULL;
}
static void start_keys(void){
  if(S.keythread) return; S.keythread = 1; S.nstdin = 1;
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20);
  pthread_create(&th, &at, key_main, NULL);
}
static void start_evthread(void){
  if(S.evthread) return; S.evthread = 1;
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20); pthread_create(&th, &at, ev_main, NULL);
}
static void open_url(const char *u){
  char c[700];
#ifdef _WIN32
  snprintf(c, sizeof c, "start \"\" \"%s\"", u);
#elif defined(__APPLE__)
  snprintf(c, sizeof c, "open \"%s\" >/dev/null 2>&1 &", u);
#else
  snprintf(c, sizeof c, "xdg-open \"%s\" >/dev/null 2>&1 &", u);
#endif
  if(system(c)){}
}
/* starts the local window server (once). Returns 0 if windows are disabled (--no-window) */
static int win_ensure(void){
  if(S.nowin) return 0;
  if(S.win.on) return 1;
  /* v2.2: native window (no browser). --window=native|browser|auto (default auto; LOGL_WINDOW overrides). auto = native when a backend exists, unless --no-browser is given. */
  { const char *wm = getenv("LOGL_WINDOW"); int m = S.winmode; if(!m && wm){ m = !strcmp(wm, "native") ? 1 : !strcmp(wm, "browser") ? 2 : 0; }
    if(m == 1) S.nwforce = 1;
    if(m != 2 && !(m == 0 && S.nobrowser && !getenv("LOGL_NW_SCRIPT"))){
      S.win.uver = 1; S.win.last = now();
      if(nw_start()){ S.win.on = 1; S.win.native = 1; start_evthread(); char mm[80]; snprintf(mm, sizeof mm, "Window: native (%s)", nw_name()); out(mm); return 1; }
      if(m == 1) out("Window: no native backend available here; using the browser");
    } }
#ifdef _WIN32
  { WSADATA wd; if(WSAStartup(MAKEWORD(2, 2), &wd)) lerr("Window: could not start the network layer"); }
#endif
  sock_t s = socket(AF_INET, SOCK_STREAM, 0); if(s == SOCK_BAD) lerr("Window: could not create a socket");
#ifndef _WIN32
  { int o = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&o, sizeof o); }
#endif
  struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons((unsigned short)S.port);
  if(bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 16)){ sclose(s); lerr("Window: could not listen on 127.0.0.1:%d (try --port N)", S.port); }
  socklen_t sl = sizeof a; getsockname(s, (struct sockaddr *)&a, &sl); S.win.port = ntohs(a.sin_port);
  snprintf(S.win.token, sizeof S.win.token, "%08llx%08llx", (ull)(rnd() * 4294967296.0), (ull)(rnd() * 4294967296.0));
  WLS = s; S.win.uver = 1; S.win.last = now(); S.win.on = 1;
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20);
  pthread_create(&th, &at, srv_accept, NULL); pthread_create(&th, &at, win_watch, NULL); start_evthread();
  char url[160]; snprintf(url, sizeof url, "http://127.0.0.1:%d/?k=%s", S.win.port, S.win.token);
  char m[220]; snprintf(m, sizeof m, "Window: %s", url); out(m);
  if(!S.nobrowser) open_url(url);
  return 1;
}

/* ================================================================ option helpers shared by the libraries */
static int oi(Stmt *x, const char *k){ for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], k)) return i; return -1; }
static double od(Stmt *x, const char *k, double d){ const char *s = og(x, k); return s && *s ? evd(s) : d; }
static Col oc(Stmt *x, const char *k, Col d){ int i = oi(x, k); return i >= 0 ? cs_(&x->o[i], 1) : d; }
static char *os_(Stmt *x, const char *k){ const char *s = og(x, k); return s ? fm(s) : NULL; }
static double vdot(const double *a, const double *b){ return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void vcross(const double *a, const double *b, double *o){ o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
static double vnorm(double *a){ double l = sqrt(vdot(a, a)); if(l > 1e-12){ a[0] /= l; a[1] /= l; a[2] /= l; } return l; }

/* ================================================================ G3D / Graphics3D v2 (z-buffer, more meshes, OBJ load/save, picking, projection) */
#define G3_MAXM 24
typedef struct { double (*V)[3]; int (*F)[3]; int nV, nF, two; char *name; } G3M;
typedef struct { char *id; int type; double size, x, y, z, rx, ry, rz, s, sx, sy, sz; int vis; Col col; } G3O;
typedef struct { double x[3], y[3], iw[3], d, sp; Col col; int obj; } G3T;
/* built-in meshes: 0 cube, 1 sphere, 2 torus, 3 pyramid, 4 cylinder, 5 cone, 6 plane, 7 diamond; loaded OBJ meshes come after */
static const char *G3BN[] = {"cube", "sphere", "torus", "pyramid", "cylinder", "cone", "plane", "diamond", NULL};
#define G3_NB 8
static struct { G3O *o; int n, cap; G3M m[G3_MAXM]; int nm, init, wire, grid; Col bg; double cam[3], tgt[3], fov, lit[3], amb; G3T *last; int nlast; } G3;
static struct { double fw[3], r[3], u[3], F; int W, H; } G3V;
static double g3n(double *a){ double l = sqrt(vdot(a, a)); if(l == 0) l = 1; a[0] /= l; a[1] /= l; a[2] /= l; return l; }
static void g3_build(int t){
  G3M *m = &G3.m[t]; double h = 0.5; m->V = xm(1024 * sizeof *m->V); m->F = xm(1024 * sizeof *m->F); m->nV = m->nF = 0; m->two = (t == 6); m->name = xs(G3BN[t]);
#define PV(a, b, c) do{ m->V[m->nV][0] = (a); m->V[m->nV][1] = (b); m->V[m->nV][2] = (c); m->nV++; }while(0)
#define PF(a, b, c) do{ m->F[m->nF][0] = (a); m->F[m->nF][1] = (b); m->F[m->nF][2] = (c); m->nF++; }while(0)
  if(t == 0){
    for(int i = 0; i < 8; i++) PV(i & 1 ? h : -h, i & 2 ? h : -h, i & 4 ? h : -h);
    static const int Q[6][4] = {{0,1,3,2},{4,5,7,6},{0,1,5,4},{2,3,7,6},{0,2,6,4},{1,3,7,5}};
    for(int q = 0; q < 6; q++){ PF(Q[q][0], Q[q][1], Q[q][2]); PF(Q[q][0], Q[q][2], Q[q][3]); }
  } else if(t == 3){
    PV(-h,-h,-h); PV(h,-h,-h); PV(h,-h,h); PV(-h,-h,h); PV(0,h,0);
    PF(0,1,4); PF(1,2,4); PF(2,3,4); PF(3,0,4); PF(0,1,2); PF(0,2,3);
  } else if(t == 1){
    int a = 10, b = 16;
    for(int i = 0; i <= a; i++) for(int j = 0; j <= b; j++){ double p = M_PI * i / a, q = 2 * M_PI * j / b; PV(h * sin(p) * cos(q), h * cos(p), h * sin(p) * sin(q)); }
    for(int i = 0; i < a; i++) for(int j = 0; j < b; j++){ int k = i * (b + 1) + j; PF(k, k + b + 1, k + 1); PF(k + 1, k + b + 1, k + b + 2); }
  } else if(t == 2){
    double R = 0.35, r = 0.15; int a = 20, b = 10;
    for(int i = 0; i <= a; i++) for(int j = 0; j <= b; j++){ double u = 2 * M_PI * i / a, v = 2 * M_PI * j / b; PV((R + r * cos(v)) * cos(u), r * sin(v), (R + r * cos(v)) * sin(u)); }
    for(int i = 0; i < a; i++) for(int j = 0; j < b; j++){ int k = i * (b + 1) + j; PF(k, k + b + 1, k + 1); PF(k + 1, k + b + 1, k + b + 2); }
  } else if(t == 4 || t == 5){
    int n = 24;
    for(int i = 0; i < n; i++){ double a = 2 * M_PI * i / n; PV(h * cos(a), -h, h * sin(a)); }
    if(t == 4){
      for(int i = 0; i < n; i++){ double a = 2 * M_PI * i / n; PV(h * cos(a), h, h * sin(a)); }
      PV(0, -h, 0); PV(0, h, 0);
      for(int i = 0; i < n; i++){ int j = (i + 1) % n; PF(i, j, n + i); PF(j, n + j, n + i); PF(2 * n, i, j); PF(2 * n + 1, n + i, n + j); }
    } else {
      PV(0, h, 0); PV(0, -h, 0);
      for(int i = 0; i < n; i++){ int j = (i + 1) % n; PF(i, j, n); PF(n + 1, i, j); }
    }
  } else if(t == 6){
    PV(-h, 0, -h); PV(h, 0, -h); PV(h, 0, h); PV(-h, 0, h); PF(0, 2, 1); PF(0, 3, 2);
  } else {
    PV(h, 0, 0); PV(-h, 0, 0); PV(0, h, 0); PV(0, -h, 0); PV(0, 0, h); PV(0, 0, -h);
    for(int a = 0; a < 2; a++) for(int b = 2; b < 4; b++) for(int c = 4; c < 6; c++) PF(a, b, c);
  }
#undef PV
#undef PF
  if(t == 6) return;                                       /* the plane is two-sided: no need to orient it */
  for(int f = 0; f < m->nF; f++){                          /* make every face point outwards */
    double *A = m->V[m->F[f][0]], *B = m->V[m->F[f][1]], *C = m->V[m->F[f][2]];
    double ab[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]}, ac[3] = {C[0] - A[0], C[1] - A[1], C[2] - A[2]}, n[3]; vcross(ab, ac, n);
    double c[3] = {(A[0] + B[0] + C[0]) / 3, (A[1] + B[1] + C[1]) / 3, (A[2] + B[2] + C[2]) / 3}, rf[3] = {c[0], c[1], c[2]};
    if(t == 3 || t == 5) rf[1] += 0.25;
    else if(t == 2){ double l = hypot(c[0], c[2]); if(l == 0) l = 1; rf[0] = c[0] - 0.35 * c[0] / l; rf[2] = c[2] - 0.35 * c[2] / l; }
    if(vdot(n, rf) < 0){ int tmp = m->F[f][1]; m->F[f][1] = m->F[f][2]; m->F[f][2] = tmp; }
  }
}
static void g3_init(void){
  if(G3.init) return; G3.init = 1;
  G3.cam[0] = 0; G3.cam[1] = 2; G3.cam[2] = 6; G3.fov = 60; G3.lit[0] = 3; G3.lit[1] = 5; G3.lit[2] = 4; G3.amb = 0.18;
  G3.bg.r = 5; G3.bg.g = 7; G3.bg.b = 22;
  for(int t = 0; t < G3_NB; t++) g3_build(t);
  G3.nm = G3_NB;
}
static G3O *g3_find(const char *id){ for(int i = 0; i < G3.n; i++) if(!strcmp(G3.o[i].id, id)) return &G3.o[i]; return NULL; }
static int g3_mesh(const char *n){ for(int i = 0; i < G3.nm; i++) if(G3.m[i].name && !strcasecmp(G3.m[i].name, n)) return i; return -1; }
static void g3_drop_last(void){ free(G3.last); G3.last = NULL; G3.nlast = 0; }
/* Wavefront OBJ (v and f lines; quads and polygons are triangulated). Result: index of the mesh, or -1 (empty) / -2 (too many meshes) */
static int g3_load_obj(const char *name, const char *text, int fit, int two){
  size_t vc = 0, vcap = 1024, fc = 0, fcap = 2048; double (*V)[3] = xm(vcap * sizeof *V); int (*F)[3] = xm(fcap * sizeof *F);
  for(const char *p = text; *p; ){
    const char *e = strchr(p, '\n'); size_t len = e ? (size_t)(e - p) : strlen(p); char *ln = xsn(p, len);
    if(ln[0] == 'v' && (ln[1] == ' ' || ln[1] == '\t')){
      double a = 0, b = 0, c = 0; sscanf(ln + 2, "%lf %lf %lf", &a, &b, &c);
      if(vc == vcap){ vcap *= 2; V = xr(V, vcap * sizeof *V); } V[vc][0] = a; V[vc][1] = b; V[vc][2] = c; vc++;
    } else if(ln[0] == 'f' && (ln[1] == ' ' || ln[1] == '\t')){
      int idx[64], ni = 0; char *q = ln + 2;
      while(*q && ni < 64){
        while(*q == ' ' || *q == '\t' || *q == '\r') q++; if(!*q) break;
        long k = strtol(q, &q, 10); if(k < 0) k = (long)vc + k + 1; if(k >= 1 && (size_t)k <= vc) idx[ni++] = (int)k - 1;
        while(*q && *q != ' ' && *q != '\t') q++;
      }
      for(int i = 1; i + 1 < ni; i++){
        if(fc == fcap){ fcap *= 2; F = xr(F, fcap * sizeof *F); } F[fc][0] = idx[0]; F[fc][1] = idx[i]; F[fc][2] = idx[i + 1]; fc++;
      }
    }
    free(ln); if(vc > 400000 || fc > 800000) break; p = e ? e + 1 : p + len;
  }
  if(!vc || !fc){ free(V); free(F); return -1; }
  if(fit){
    double mn[3] = {1e300, 1e300, 1e300}, mx[3] = {-1e300, -1e300, -1e300};
    for(size_t i = 0; i < vc; i++) for(int k = 0; k < 3; k++){ if(V[i][k] < mn[k]) mn[k] = V[i][k]; if(V[i][k] > mx[k]) mx[k] = V[i][k]; }
    double ext = fmax(mx[0] - mn[0], fmax(mx[1] - mn[1], mx[2] - mn[2])); if(ext < 1e-12) ext = 1;
    for(size_t i = 0; i < vc; i++) for(int k = 0; k < 3; k++) V[i][k] = (V[i][k] - (mn[k] + mx[k]) / 2) / ext;
  }
  int mi = g3_mesh(name);
  if(mi >= 0 && mi < G3_NB) mi = -3;
  if(mi == -3){ free(V); free(F); return -2; }
  if(mi < 0){ if(G3.nm >= G3_MAXM){ free(V); free(F); return -2; } mi = G3.nm++; G3.m[mi].name = xs(name); }
  else { free(G3.m[mi].V); free(G3.m[mi].F); }
  G3M *m = &G3.m[mi]; m->V = V; m->F = F; m->nV = (int)vc; m->nF = (int)fc; m->two = two; g3_drop_last();
  return mi;
}
static void g3_xform(G3O *o, G3M *m, double (*P)[3]){
  double sc = o->size * o->s, cxr = cos(o->rx), sxr = sin(o->rx), cyr = cos(o->ry), syr = sin(o->ry), czr = cos(o->rz), szr = sin(o->rz);
  for(int v = 0; v < m->nV; v++){
    double x = m->V[v][0] * sc * o->sx, y = m->V[v][1] * sc * o->sy, z = m->V[v][2] * sc * o->sz, t;
    t = y * cxr - z * sxr; z = y * sxr + z * cxr; y = t;
    t = x * cyr + z * syr; z = -x * syr + z * cyr; x = t;
    t = x * czr - y * szr; y = x * szr + y * czr; x = t;
    P[v][0] = x + o->x; P[v][1] = y + o->y; P[v][2] = z + o->z;
  }
}
static void g3_basis(int W, int H){
  for(int i = 0; i < 3; i++) G3V.fw[i] = G3.tgt[i] - G3.cam[i];
  if(vdot(G3V.fw, G3V.fw) < 1e-18) G3V.fw[2] = -1;
  g3n(G3V.fw); double up[3] = {0, 1, 0}; vcross(G3V.fw, up, G3V.r);
  if(vdot(G3V.r, G3V.r) < 1e-12){ G3V.r[0] = 1; G3V.r[1] = G3V.r[2] = 0; }
  g3n(G3V.r); vcross(G3V.r, G3V.fw, G3V.u);
  G3V.W = W; G3V.H = H; G3V.F = H / 2.0 / tan(G3.fov * M_PI / 360.0);
}
static int g3_proj(const double *P, double *sx, double *sy, double *z){
  double q[3] = {P[0] - G3.cam[0], P[1] - G3.cam[1], P[2] - G3.cam[2]}, zz = vdot(q, G3V.fw); if(zz < 0.1) return 0;
  *sx = G3V.W / 2.0 + G3V.F * vdot(q, G3V.r) / zz; *sy = G3V.H / 2.0 - G3V.F * vdot(q, G3V.u) / zz; *z = zz; return 1;
}
static void g3_line3(FB *f, const double *A, const double *B, Col c){
  double a[3] = {A[0], A[1], A[2]}, b[3] = {B[0], B[1], B[2]}, qa[3], qb[3];
  for(int i = 0; i < 3; i++){ qa[i] = a[i] - G3.cam[i]; qb[i] = b[i] - G3.cam[i]; }
  double za = vdot(qa, G3V.fw), zb = vdot(qb, G3V.fw); if(za < 0.1 && zb < 0.1) return;
  if(za < 0.1){ double t = (0.1 - za) / (zb - za); for(int i = 0; i < 3; i++) a[i] += (b[i] - a[i]) * t; }
  else if(zb < 0.1){ double t = (0.1 - zb) / (za - zb); for(int i = 0; i < 3; i++) b[i] += (a[i] - b[i]) * t; }
  double x0, y0, z0, x1, y1, z1; if(!g3_proj(a, &x0, &y0, &z0) || !g3_proj(b, &x1, &y1, &z1)) return;
  if(fabs(x0) > 1e6 || fabs(y0) > 1e6 || fabs(x1) > 1e6 || fabs(y1) > 1e6) return;
  fb_line(f, (ll)lround(x0), (ll)lround(y0), (ll)lround(x1), (ll)lround(y1), c);
}
static void fb_tri_z(FB *f, float *zb, const double *x, const double *y, const double *iw, Col c){
  double area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]); if(fabs(area) < 1e-12) return;
  int x0 = (int)floor(fmin(fmin(x[0], x[1]), x[2])), x1 = (int)ceil(fmax(fmax(x[0], x[1]), x[2]));
  int y0 = (int)floor(fmin(fmin(y[0], y[1]), y[2])), y1 = (int)ceil(fmax(fmax(y[0], y[1]), y[2]));
  if(x0 < 0) x0 = 0; if(y0 < 0) y0 = 0; if(x1 > f->w - 1) x1 = f->w - 1; if(y1 > f->h - 1) y1 = f->h - 1;
  for(int j = y0; j <= y1; j++) for(int i = x0; i <= x1; i++){
    double px = i + 0.5, py = j + 0.5;
    double w0 = ((x[1] - px) * (y[2] - py) - (y[1] - py) * (x[2] - px)) / area, w1 = ((x[2] - px) * (y[0] - py) - (y[2] - py) * (x[0] - px)) / area, w2 = 1 - w0 - w1;
    if(w0 >= -1e-9 && w1 >= -1e-9 && w2 >= -1e-9){
      float iz = (float)(w0 * iw[0] + w1 * iw[1] + w2 * iw[2]); size_t k = (size_t)j * f->w + i;
      if(iz > zb[k]){ zb[k] = iz; fb_put(f, i, j, c); }
    }
  }
}
static unsigned char clamp8(double v){ return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v); }
static void g3_render(void){
  if(!S.fb) S.fb = fb_new(320, 180);
  FB *f = S.fb; int W = f->w, H = f->h; g3_basis(W, H);
  double L[3] = {G3.lit[0], G3.lit[1], G3.lit[2]}; g3n(L);
  G3T *tr = NULL; int nt = 0, ct = 0;
  for(int oi_ = 0; oi_ < G3.n; oi_++){
    G3O *o = &G3.o[oi_]; if(!o->vis || o->type < 0 || o->type >= G3.nm) continue; G3M *m = &G3.m[o->type];
    double (*P)[3] = xm((size_t)(m->nV + 1) * sizeof *P); g3_xform(o, m, P);
    for(int fi = 0; fi < m->nF; fi++){
      double *A = P[m->F[fi][0]], *B = P[m->F[fi][1]], *C = P[m->F[fi][2]];
      double ab[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]}, ac[3] = {C[0] - A[0], C[1] - A[1], C[2] - A[2]}, N[3]; vcross(ab, ac, N); g3n(N);
      double M[3] = {(A[0] + B[0] + C[0]) / 3, (A[1] + B[1] + C[1]) / 3, (A[2] + B[2] + C[2]) / 3}, E[3] = {G3.cam[0] - M[0], G3.cam[1] - M[1], G3.cam[2] - M[2]}; g3n(E);
      if(vdot(N, E) <= 0){ if(!m->two) continue; N[0] = -N[0]; N[1] = -N[1]; N[2] = -N[2]; }
      G3T t; int bad = 0; double *Q3[3] = {A, B, C};
      for(int k = 0; k < 3; k++){
        double q[3] = {Q3[k][0] - G3.cam[0], Q3[k][1] - G3.cam[1], Q3[k][2] - G3.cam[2]}, z = vdot(q, G3V.fw);
        if(z < 0.1){ bad = 1; break; }
        t.x[k] = W / 2.0 + G3V.F * vdot(q, G3V.r) / z; t.y[k] = H / 2.0 - G3V.F * vdot(q, G3V.u) / z; t.iw[k] = 1.0 / z;
      }
      if(bad) continue;
      double Hh[3] = {L[0] + E[0], L[1] + E[1], L[2] + E[2]}; g3n(Hh);
      t.d = G3.amb + (1 - G3.amb) * fmax(0, vdot(N, L)); t.sp = 0.5 * pow(fmax(0, vdot(N, Hh)), 30); t.col = o->col; t.obj = oi_;
      if(nt == ct){ ct = ct ? ct * 2 : 256; tr = xr(tr, (size_t)ct * sizeof(G3T)); }
      tr[nt++] = t;
    }
    free(P);
  }
  fb_rect(f, 0, 0, W, H, G3.bg);
  if(G3.grid){                                             /* ground grid on y = 0 with coloured X (red) and Z (blue) axes */
    Col gc = {42, 52, 74}, ax = {200, 60, 60}, az = {60, 90, 220};
    for(int i = -10; i <= 10; i++){
      double a1[3] = {i, 0, -10}, b1[3] = {i, 0, 10}, a2[3] = {-10, 0, i}, b2[3] = {10, 0, i};
      g3_line3(f, a1, b1, i == 0 ? az : gc); g3_line3(f, a2, b2, i == 0 ? ax : gc);
    }
  }
  float *zb = calloc((size_t)W * H, sizeof(float)); if(!zb){ fputs("out of memory\n", stderr); exit(3); }
  for(int i = 0; i < nt; i++){
    G3T *t = &tr[i]; Col c = {clamp8(floor(t->col.r * t->d + 255 * t->sp)), clamp8(floor(t->col.g * t->d + 255 * t->sp)), clamp8(floor(t->col.b * t->d + 255 * t->sp))};
    if(!G3.wire) fb_tri_z(f, zb, t->x, t->y, t->iw, c);
    else for(int k = 0; k < 3; k++){ int k2 = (k + 1) % 3; fb_line(f, (ll)lround(t->x[k]), (ll)lround(t->y[k]), (ll)lround(t->x[k2]), (ll)lround(t->y[k2]), c); }
  }
  free(zb); g3_drop_last(); G3.last = tr; G3.nlast = nt;      /* kept for G3D:Pick */
}
static int g3_pick(double px, double py){
  int best = -1; float bz = 0;
  for(int i = 0; i < G3.nlast; i++){
    G3T *t = &G3.last[i]; const double *x = t->x, *y = t->y; double area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]); if(fabs(area) < 1e-12) continue;
    double w0 = ((x[1] - px) * (y[2] - py) - (y[1] - py) * (x[2] - px)) / area, w1 = ((x[2] - px) * (y[0] - py) - (y[2] - py) * (x[0] - px)) / area, w2 = 1 - w0 - w1;
    if(w0 >= 0 && w1 >= 0 && w2 >= 0){ float iz = (float)(w0 * t->iw[0] + w1 * t->iw[1] + w2 * t->iw[2]); if(iz > bz){ bz = iz; best = t->obj; } }
  }
  return best;
}
static int g3_save_obj(const char *path){
  Buf b = {0}; bs(&b, "# exported by logl\n"); int voff = 1; char t[160];
  for(int i = 0; i < G3.n; i++){
    G3O *o = &G3.o[i]; if(o->type < 0 || o->type >= G3.nm) continue; G3M *m = &G3.m[o->type];
    double (*P)[3] = xm((size_t)(m->nV + 1) * sizeof *P); g3_xform(o, m, P);
    snprintf(t, sizeof t, "o %s\n", o->id); bs(&b, t);
    for(int v = 0; v < m->nV; v++){ snprintf(t, sizeof t, "v %.6f %.6f %.6f\n", P[v][0], P[v][1], P[v][2]); bs(&b, t); }
    for(int fi = 0; fi < m->nF; fi++){ snprintf(t, sizeof t, "f %d %d %d\n", m->F[fi][0] + voff, m->F[fi][1] + voff, m->F[fi][2] + voff); bs(&b, t); }
    voff += m->nV; free(P);
  }
  int r = writefile(path, btake(&b), (size_t)b.n, "wb"); free(b.s); return r;
}
static const char *g3_id(Stmt *x){      /* Id may use {variables}: "Id;box{i}" */
  static char idb[256]; const char *r = og(x, "id"); if(!r) return NULL; char *f = fm(r); snprintf(idb, sizeof idb, "%s", f); free(f); return idb;
}
static void do_g3d(Stmt *x){
  win_ensure(); g3_init();
  char op[32]; snprintf(op, sizeof op, "%s", hw_(x, 1)); for(char *c = op; *c; c++) *c = (char)tolower((unsigned char)*c);
  if(!strcmp(op, "render")){ g3_render(); return; }
  if(!strcmp(op, "clear")){ for(int i = 0; i < G3.n; i++) free(G3.o[i].id); G3.n = 0; g3_drop_last(); return; }
  if(!strcmp(op, "scene")){
    int i = oi(x, "bg"); if(i >= 0) G3.bg = cs_(&x->o[i], 1);
    const char *m = og(x, "mode"); if(m) G3.wire = !strcasecmp(m, "wire");
    double fv = od(x, "fov", 0); if(fv) G3.fov = fv;
    G3.amb = od(x, "ambient", G3.amb); if(G3.amb < 0) G3.amb = 0; if(G3.amb > 1) G3.amb = 1;
    G3.grid = od(x, "grid", G3.grid) != 0;
    if(!S.fb) S.fb = fb_new(320, 180);
    return;
  }
  if(!strcmp(op, "camera")){
    G3.cam[0] = od(x, "x", G3.cam[0]); G3.cam[1] = od(x, "y", G3.cam[1]); G3.cam[2] = od(x, "z", G3.cam[2]);
    G3.tgt[0] = od(x, "tx", G3.tgt[0]); G3.tgt[1] = od(x, "ty", G3.tgt[1]); G3.tgt[2] = od(x, "tz", G3.tgt[2]); G3.fov = od(x, "fov", G3.fov); return;
  }
  if(!strcmp(op, "orbit")){                                /* camera around the target: Yaw/Pitch (degrees), Dist, or relative DYaw/DPitch/Zoom */
    G3.tgt[0] = od(x, "tx", G3.tgt[0]); G3.tgt[1] = od(x, "ty", G3.tgt[1]); G3.tgt[2] = od(x, "tz", G3.tgt[2]);
    double d[3] = {G3.cam[0] - G3.tgt[0], G3.cam[1] - G3.tgt[1], G3.cam[2] - G3.tgt[2]}, dist = sqrt(vdot(d, d)); if(dist < 1e-6){ dist = 6; d[2] = 6; }
    double yaw = atan2(d[0], d[2]) * 180 / M_PI, pit = asin(fmax(-1, fmin(1, d[1] / dist))) * 180 / M_PI;
    yaw = od(x, "yaw", yaw) + od(x, "dyaw", 0); pit = od(x, "pitch", pit) + od(x, "dpitch", 0); if(pit > 89) pit = 89; if(pit < -89) pit = -89;
    dist = od(x, "dist", dist) * od(x, "zoom", 1); if(dist < 0.2) dist = 0.2; if(dist > 1000) dist = 1000;
    double ya = yaw * M_PI / 180, pa = pit * M_PI / 180;
    G3.cam[0] = G3.tgt[0] + dist * cos(pa) * sin(ya); G3.cam[1] = G3.tgt[1] + dist * sin(pa); G3.cam[2] = G3.tgt[2] + dist * cos(pa) * cos(ya); return;
  }
  if(!strcmp(op, "light")){ G3.lit[0] = od(x, "x", G3.lit[0]); G3.lit[1] = od(x, "y", G3.lit[1]); G3.lit[2] = od(x, "z", G3.lit[2]); return; }
  if(!strcmp(op, "load")){                                 /* G3D:Load Name;ship File;ship.obj [Fit;0] [Twosided;0] */
    const char *nm = og(x, "name"), *fo = og(x, "file"); if(!nm || !*nm || !fo) lerr("G3D:Load needs Name and File, for example \"Name;ship\",\"File;ship.obj\"");
    char *fe = fm(fo), *p = fpath(fe, "G3D:Load"); char *tx = readfile(p, NULL); if(!tx){ char tmp[200]; snprintf(tmp, sizeof tmp, "%s", fe); free(p); free(fe); lerr("G3D:Load: could not read %s", tmp); }
    int r = g3_load_obj(nm, tx, od(x, "fit", 1) != 0, od(x, "twosided", 1) != 0); free(tx); free(p); free(fe);
    if(r == -1) lerr("G3D:Load: the file has no vertices or faces (only OBJ with v and f lines)"); if(r == -2) lerr("G3D:Load: too many meshes, or that name is a built-in shape"); return;
  }
  if(!strcmp(op, "save")){
    const char *fo = og(x, "file"); if(!fo) lerr("G3D:Save needs File, for example \"File;scene.obj\"");
    char *fe = fm(fo), *p = fpath(fe, "G3D:Save"); int r = g3_save_obj(p); free(p); if(r){ char tmp[200]; snprintf(tmp, sizeof tmp, "%s", fe); free(fe); lerr("G3D:Save: could not write %s", tmp); } free(fe); return;
  }
  if(!strcmp(op, "list")){ Val l = Vl(); for(int i = 0; i < G3.n; i++) lpush(LP(l), Vs(G3.o[i].id)); into(x, l); return; }
  if(!strcmp(op, "meshes")){ Val l = Vl(); for(int i = 0; i < G3.nm; i++) lpush(LP(l), Vs(G3.m[i].name)); into(x, l); return; }
  if(!strcmp(op, "pick")){                                 /* G3D:Pick X;mx Y;my Into;v -> id of the object under that pixel of the last Render ("" if none) */
    int b = g3_pick(od(x, "x", -1), od(x, "y", -1)); into(x, Vs(b >= 0 && b < G3.n ? G3.o[b].id : "")); return;
  }
  if(!strcmp(op, "project")){                              /* G3D:Project Id;a Into;p  or  X;1 Y;2 Z;3 -> [screen x, screen y, depth] ([] if behind the camera) */
    if(!S.fb) S.fb = fb_new(320, 180); g3_basis(S.fb->w, S.fb->h); double P[3], sx, sy, z; const char *id = g3_id(x);
    if(id && *id){ G3O *o = g3_find(id); if(!o) lerr("G3D: object does not exist %s", id); P[0] = o->x; P[1] = o->y; P[2] = o->z; }
    else { P[0] = od(x, "x", 0); P[1] = od(x, "y", 0); P[2] = od(x, "z", 0); }
    Val l = Vl(); if(g3_proj(P, &sx, &sy, &z)){ lpush(LP(l), Vn(floor(sx))); lpush(LP(l), Vn(floor(sy))); lpush(LP(l), Vn(z)); } into(x, l); return;
  }
  const char *id = g3_id(x); if(!id || !*id) lerr("G3D: Id is missing, for example \"Id;box\"");
  if(!strcmp(op, "remove")){
    for(int i = 0; i < G3.n; i++) if(!strcmp(G3.o[i].id, id)){ free(G3.o[i].id); memmove(&G3.o[i], &G3.o[i + 1], (size_t)(G3.n - i - 1) * sizeof(G3O)); G3.n--; g3_drop_last(); break; }
    return;
  }
  if(!strcmp(op, "info")){                                 /* G3D:Info Id;a Into;d -> dictionary with x, y, z, rx, ry, rz, s, sx, sy, sz, size, mesh, visible, color */
    G3O *o = g3_find(id); if(!o) lerr("G3D: object does not exist %s", id); Val d = Vd(); Dict *D = DP(d);
    dset(D, "x", Vn(o->x)); dset(D, "y", Vn(o->y)); dset(D, "z", Vn(o->z)); dset(D, "rx", Vn(o->rx)); dset(D, "ry", Vn(o->ry)); dset(D, "rz", Vn(o->rz));
    dset(D, "s", Vn(o->s)); dset(D, "sx", Vn(o->sx)); dset(D, "sy", Vn(o->sy)); dset(D, "sz", Vn(o->sz)); dset(D, "size", Vn(o->size));
    dset(D, "mesh", Vs(G3.m[o->type].name)); dset(D, "visible", Vn(o->vis));
    Val c = Vl(); lpush(LP(c), Vn(o->col.r)); lpush(LP(c), Vn(o->col.g)); lpush(LP(c), Vn(o->col.b)); dset(D, "color", c); into(x, d); return;
  }
  if(!strcmp(op, "set")){
    G3O *o = g3_find(id); if(!o) lerr("G3D: object does not exist %s", id);
    o->x = od(x, "x", o->x); o->y = od(x, "y", o->y); o->z = od(x, "z", o->z); o->rx = od(x, "rx", o->rx); o->ry = od(x, "ry", o->ry); o->rz = od(x, "rz", o->rz); o->s = od(x, "s", o->s);
    o->sx = od(x, "sx", o->sx); o->sy = od(x, "sy", o->sy); o->sz = od(x, "sz", o->sz); o->size = od(x, "size", o->size); o->vis = od(x, "visible", o->vis) != 0;
    int ci = oi(x, "color"); if(ci >= 0) o->col = cs_(&x->o[ci], 1);
    const char *mn = og(x, "mesh"); if(mn){ int mi = g3_mesh(mn); if(mi < 0) lerr("G3D: unknown mesh: %s", mn); o->type = mi; }
    return;
  }
  int ty = -1; for(int i = 0; G3BN[i]; i++) if(!strcmp(op, G3BN[i])) ty = i;
  if(!strcmp(op, "object")){ const char *mn = og(x, "mesh"); if(!mn) lerr("G3D:Object needs Mesh, for example \"Mesh;ship\" (a built-in shape or one loaded with G3D:Load)"); ty = g3_mesh(mn); if(ty < 0) lerr("G3D: unknown mesh: %s", mn); }
  if(ty < 0) lerr("Unknown G3D operation: %s\n  -> Valid: cube, sphere, torus, pyramid, cylinder, cone, plane, diamond, object, set, remove, info, list, meshes, load, save, pick, project, render, clear, scene, camera, orbit, light", hw_(x, 1));
  G3O no; memset(&no, 0, sizeof no); no.type = ty; no.size = od(x, "size", 1); no.x = od(x, "x", 0); no.y = od(x, "y", 0); no.z = od(x, "z", 0);
  no.rx = od(x, "rx", 0); no.ry = od(x, "ry", 0); no.rz = od(x, "rz", 0); no.s = od(x, "s", 1); no.sx = od(x, "sx", 1); no.sy = od(x, "sy", 1); no.sz = od(x, "sz", 1); no.vis = od(x, "visible", 1) != 0;
  no.col.r = 74; no.col.g = 163; no.col.b = 255;
  int ci = oi(x, "color"); if(ci >= 0) no.col = cs_(&x->o[ci], 1);
  G3O *o = g3_find(id);
  if(o){ no.id = o->id; *o = no; }
  else { if(G3.n == G3.cap){ G3.cap = G3.cap ? G3.cap * 2 : 16; G3.o = xr(G3.o, (size_t)G3.cap * sizeof(G3O)); } no.id = xs(id); G3.o[G3.n++] = no; }
}

/* ================================================================ Dyn2D (2DDynamics): sprites, physics, tweens, collisions */
typedef struct { int p; double from, to, t0, dur; int ease; } Tw;
typedef struct { char *id; int shape, layer, vis, bounds, seq, ntw, tsz; double x, y, w, h, r, vx, vy, ax, ay, bounce; Col col; char *text; Tw tw[4]; } Sp;
static struct { Sp *s; int n, cap, seq; } D2;
static const char *SPN[] = {"x", "y", "w", "h", "r", "vx", "vy", "ax", "ay", "bounce", NULL};
static double *sp_pi(Sp *s, int i){ double *P[] = {&s->x, &s->y, &s->w, &s->h, &s->r, &s->vx, &s->vy, &s->ax, &s->ay, &s->bounce}; return P[i]; }
static int sp_pidx(const char *p){ for(int i = 0; SPN[i]; i++) if(!strcasecmp(p, SPN[i])) return i; return -1; }
static Sp *sp_find(const char *id){ for(int i = 0; i < D2.n; i++) if(!strcmp(D2.s[i].id, id)) return &D2.s[i]; return NULL; }
static void sp_box(Sp *s, double *l, double *t, double *r, double *b){
  if(s->shape == 1){ *l = s->x - s->r; *t = s->y - s->r; *r = s->x + s->r; *b = s->y + s->r; }
  else if(s->shape == 2){ int sc = s->tsz / 8; if(sc < 1) sc = 1; *l = s->x; *t = s->y; *r = s->x + (s->text ? (double)strlen(s->text) : 0) * 4 * sc; *b = s->y + 5 * sc; }
  else { *l = s->x; *t = s->y; *r = s->x + s->w; *b = s->y + s->h; }
}
static int sp_hit(Sp *a, Sp *b){
  if(a->shape == 1 && b->shape == 1){ double dx = a->x - b->x, dy = a->y - b->y, rr = a->r + b->r; return dx * dx + dy * dy <= rr * rr; }
  if(a->shape == 1 || b->shape == 1){
    Sp *c = a->shape == 1 ? a : b, *o = c == a ? b : a; double l, t, r, bt; sp_box(o, &l, &t, &r, &bt);
    double qx = fmax(l, fmin(c->x, r)), qy = fmax(t, fmin(c->y, bt)), dx = c->x - qx, dy = c->y - qy; return dx * dx + dy * dy <= c->r * c->r;
  }
  double l1, t1, r1, b1, l2, t2, r2, b2; sp_box(a, &l1, &t1, &r1, &b1); sp_box(b, &l2, &t2, &r2, &b2);
  return l1 < r2 && l2 < r1 && t1 < b2 && t2 < b1;
}
static int sp_pt(Sp *s, double px, double py){
  if(s->shape == 1){ double dx = px - s->x, dy = py - s->y; return dx * dx + dy * dy <= s->r * s->r; }
  double l, t, r, b; sp_box(s, &l, &t, &r, &b); return px >= l && px <= r && py >= t && py <= b;
}
static void sp_apply(Stmt *x, Sp *s){
  for(int i = 0; SPN[i]; i++){ double *p = sp_pi(s, i); *p = od(x, SPN[i], *p); }
  const char *sh = og(x, "shape");
  if(sh && *sh){ s->shape = !strcasecmp(sh, "rect") ? 0 : !strcasecmp(sh, "circle") ? 1 : !strcasecmp(sh, "text") ? 2 : (lerr("Dyn2D: Shape must be rect, circle or text"), 0); }
  s->col = oc(x, "color", s->col); s->layer = (int)od(x, "layer", s->layer); s->tsz = (int)od(x, "size", s->tsz);
  const char *v = og(x, "visible"); if(v && *v) s->vis = evi(v) != 0;
  v = og(x, "bounds"); if(v && *v) s->bounds = evi(v) != 0;
  char *tx = os_(x, "text"); if(tx){ free(s->text); s->text = tx; }
}
static double ease_(int e, double p){ return e == 1 ? p * p : e == 2 ? 1 - (1 - p) * (1 - p) : e == 3 ? (p < 0.5 ? 2 * p * p : 1 - 2 * (1 - p) * (1 - p)) : p; }
static void do_dyn(Stmt *x){
  win_ensure();
  char op[32]; snprintf(op, sizeof op, "%s", hw_(x, 1)); for(char *c = op; *c; c++) *c = (char)tolower((unsigned char)*c);
  const char *id = og(x, "id");
  if(!strcmp(op, "sprite")){
    if(!id || !*id) lerr("Dyn2D:Sprite needs Id");
    Sp *s = sp_find(id);
    if(!s){
      if(D2.n == D2.cap){ D2.cap = D2.cap ? D2.cap * 2 : 16; D2.s = xr(D2.s, (size_t)D2.cap * sizeof(Sp)); }
      s = &D2.s[D2.n++]; memset(s, 0, sizeof *s); s->id = xs(id); s->w = s->h = 10; s->r = 5; s->bounce = 1; s->vis = 1; s->tsz = 8; s->seq = D2.seq++;
      s->col.r = s->col.g = s->col.b = 255;
    }
    sp_apply(x, s);
  } else if(!strcmp(op, "set")){
    Sp *s = id ? sp_find(id) : NULL; if(!s) lerr("Dyn2D: sprite not found: %s", id ? id : "(no Id)"); sp_apply(x, s);
  } else if(!strcmp(op, "remove")){
    Sp *s = id ? sp_find(id) : NULL; if(!s) lerr("Dyn2D: sprite not found: %s", id ? id : "(no Id)");
    free(s->id); free(s->text); memmove(s, s + 1, (size_t)(D2.s + D2.n - 1 - s) * sizeof(Sp)); D2.n--;
  } else if(!strcmp(op, "clear")){
    for(int i = 0; i < D2.n; i++){ free(D2.s[i].id); free(D2.s[i].text); } D2.n = 0;
  } else if(!strcmp(op, "tween")){
    Sp *s = id ? sp_find(id) : NULL; if(!s) lerr("Dyn2D: sprite not found: %s", id ? id : "(no Id)");
    const char *pr = og(x, "prop"); int pi = pr ? sp_pidx(pr) : -1; if(pi < 0) lerr("Dyn2D:Tween needs Prop (x, y, w, h, r, vx, vy, ax, ay or bounce)");
    const char *ez = og(x, "ease"); int ea = !ez ? 0 : !strcasecmp(ez, "in") ? 1 : !strcasecmp(ez, "out") ? 2 : !strcasecmp(ez, "inout") ? 3 : 0;
    double to = od(x, "to", *sp_pi(s, pi)), from = od(x, "from", *sp_pi(s, pi)), ms = od(x, "ms", 1000); if(ms < 1) ms = 1;
    int k = -1; for(int i = 0; i < s->ntw; i++) if(s->tw[i].p == pi) k = i;
    if(k < 0){ if(s->ntw >= 4) lerr("Dyn2D: too many tweens on one sprite (max 4)"); k = s->ntw++; }
    s->tw[k].p = pi; s->tw[k].from = from; s->tw[k].to = to; s->tw[k].t0 = now(); s->tw[k].dur = ms; s->tw[k].ease = ea; *sp_pi(s, pi) = from;
  } else if(!strcmp(op, "step")){
    double dt = od(x, "dt", 1), tn = now(); int W = S.fb ? S.fb->w : 320, H = S.fb ? S.fb->h : 180;
    for(int i = 0; i < D2.n; i++){
      Sp *s = &D2.s[i];
      for(int k = 0; k < s->ntw; ){
        Tw *w = &s->tw[k]; double p = (tn - w->t0) * 1000.0 / w->dur; int done = p >= 1; if(done) p = 1;
        *sp_pi(s, w->p) = w->from + (w->to - w->from) * ease_(w->ease, p);
        if(done){ memmove(w, w + 1, (size_t)(s->ntw - k - 1) * sizeof(Tw)); s->ntw--; } else k++;
      }
      s->vx += s->ax * dt; s->vy += s->ay * dt; s->x += s->vx * dt; s->y += s->vy * dt;
      if(s->bounds){
        double l, t, r, b; sp_box(s, &l, &t, &r, &b);
        if(l < 0){ s->x -= l; s->vx = -s->vx * s->bounce; } if(r > W){ s->x -= r - W; s->vx = -s->vx * s->bounce; }
        if(t < 0){ s->y -= t; s->vy = -s->vy * s->bounce; } if(b > H){ s->y -= b - H; s->vy = -s->vy * s->bounce; }
      }
    }
  } else if(!strcmp(op, "draw")){
    if(!S.fb) S.fb = fb_new(320, 180);
    int ci = oi(x, "clear"); if(ci >= 0) fb_rect(S.fb, 0, 0, S.fb->w, S.fb->h, cs_(&x->o[ci], 1));
    int *ord = xm((size_t)(D2.n + 1) * sizeof(int)); for(int i = 0; i < D2.n; i++) ord[i] = i;
    for(int i = 1; i < D2.n; i++){ int v = ord[i], j = i - 1; while(j >= 0 && (D2.s[ord[j]].layer > D2.s[v].layer || (D2.s[ord[j]].layer == D2.s[v].layer && D2.s[ord[j]].seq > D2.s[v].seq))){ ord[j + 1] = ord[j]; j--; } ord[j + 1] = v; }
    for(int i = 0; i < D2.n; i++){
      Sp *s = &D2.s[ord[i]]; if(!s->vis) continue;
      if(s->shape == 1) fb_circle(S.fb, (ll)lround(s->x), (ll)lround(s->y), (ll)lround(s->r), s->col, 1);
      else if(s->shape == 2){ int sc = s->tsz / 8; if(sc < 1) sc = 1; fb_text(S.fb, (ll)lround(s->x), (ll)lround(s->y), s->text ? s->text : "", s->col, sc); }
      else fb_rect(S.fb, (ll)lround(s->x), (ll)lround(s->y), (ll)lround(s->w), (ll)lround(s->h), s->col);
    }
    free(ord);
  } else if(!strcmp(op, "hit")){
    const char *ia = og(x, "a"), *ib = og(x, "b"); Sp *a = ia ? sp_find(ia) : NULL; if(!a) lerr("Dyn2D:Hit: sprite not found: %s", ia ? ia : "(no A)");
    int r;
    if(ib){ Sp *b = sp_find(ib); if(!b) lerr("Dyn2D:Hit: sprite not found: %s", ib); r = sp_hit(a, b); }
    else if(og(x, "x") && og(x, "y")) r = sp_pt(a, od(x, "x", 0), od(x, "y", 0));
    else lerr("Dyn2D:Hit needs B, or X and Y for a point test");
    into(x, Vn(r));
  } else if(!strcmp(op, "get")){
    Sp *s = id ? sp_find(id) : NULL; if(!s) lerr("Dyn2D: sprite not found: %s", id ? id : "(no Id)");
    const char *pr = og(x, "prop"); int pi = pr ? sp_pidx(pr) : -1; if(pi < 0) lerr("Dyn2D:Get needs Prop");
    into(x, Vn(*sp_pi(s, pi)));
  } else lerr("Dyn2D: unknown operation: %s (use Sprite, Set, Remove, Clear, Tween, Step, Draw, Hit or Get)", hw_(x, 1));
}

/* ================================================================ UI (UIVisuals): Button, Label, Slider, Check, TextBox, Set, Clear */
enum { UW_BUTTON, UW_LABEL, UW_SLIDER, UW_CHECK, UW_TEXTBOX, UW_TEXTAREA, UW_DROPDOWN, UW_LIST, UW_PROGRESS, UW_TITLE, UW_SEP, UW_BREAK };
static const char *UWN[] = {"button", "label", "slider", "check", "textbox", "textarea", "dropdown", "list", "progress", "title", "separator", "break", NULL};
typedef struct { char *id, *text, *val, *opts, *syn, *cur; int type, rows, cols, go; double mn, mx; unsigned rev; Scope *sc; } UW;
static struct { UW *w; int n, cap; } UI;
static int ui_isstr(int t){ return t == UW_TEXTBOX || t == UW_TEXTAREA || t == UW_DROPDOWN || t == UW_LIST; }
static int ui_isvar(int t){ return ui_isstr(t) || t == UW_SLIDER || t == UW_CHECK; }
static UW *ui_find(const char *id){ for(int i = 0; i < UI.n; i++) if(!strcmp(UI.w[i].id, id)) return &UI.w[i]; return NULL; }
static void ui_json(Buf *b){                                /* caller holds WM */
  Val root = Vd(); Dict *D = DP(root); dset(D, "v", Vn(S.win.uver));
  Val l = Vl();
  for(int i = 0; i < UI.n; i++){
    UW *w = &UI.w[i]; Val d = Vd(); Dict *E = DP(d);
    dset(E, "id", Vs(w->id)); dset(E, "t", Vs(UWN[w->type])); dset(E, "text", Vs(w->text)); dset(E, "val", Vs(w->val));
    dset(E, "min", Vn(w->mn)); dset(E, "max", Vn(w->mx)); dset(E, "rev", Vn(w->rev));
    dset(E, "opts", Vs(w->opts ? w->opts : "")); dset(E, "syn", Vs(w->syn ? w->syn : "")); dset(E, "rows", Vn(w->rows)); dset(E, "cols", Vn(w->cols)); dset(E, "goto", Vn(w->go));
    lpush(LP(l), d);
  }
  dset(D, "w", l); jdump(b, root); vdrop(root);
}
/* called by the server thread when the user edits a widget */
static int ui_user(const char *id, const char *val, const char *sub){
  (void)sub; int num = 0; pthread_mutex_lock(&WM);
  UW *w = ui_find(id);
  if(w){ num = w->type == UW_SLIDER || w->type == UW_CHECK; if(ui_isvar(w->type)){ free(w->val); w->val = xs(val); } }
  pthread_mutex_unlock(&WM); return num;
}
/* big text from a TextArea (POST /put): too large for the event URL, so it goes straight into the widget and a normal input event is queued */
static void ui_put(const char *id, const char *body, size_t len){
  pthread_mutex_lock(&WM); UW *w = ui_find(id); int ok = w && w->type == UW_TEXTAREA;
  if(ok){ free(w->val); w->val = xsn(body, len); }
  pthread_mutex_unlock(&WM);
  if(ok){ Ev ev; memset(&ev, 0, sizeof ev); ev.kind = EV_UI; snprintf(ev.sub, sizeof ev.sub, "input"); snprintf(ev.id, sizeof ev.id, "%s", id); eq_push(&ev); }
}
static void ui_cursor(const char *id, const char *val){      /* "line,col,selStart,selEnd" of a TextArea: stored, no event */
  pthread_mutex_lock(&WM); UW *w = ui_find(id); if(w){ free(w->cur); w->cur = xs(val); } pthread_mutex_unlock(&WM);
}
/* runs in the event thread: the widget value becomes the variable named like its Id */
static void ui_var(const char *id, const char *val){
  pthread_mutex_lock(&WM); UW *w = ui_find(id); Scope *sc = w ? w->sc : NULL; int ty = w ? w->type : -1;
  char *sv = (w && ui_isstr(ty)) ? xs(w->val) : NULL; pthread_mutex_unlock(&WM);
  if(!sc || !ui_isvar(ty)){ free(sv); return; }
  if(sv){ dset(sc->v, id, Vs(sv)); free(sv); } else dset(sc->v, id, Vn(atof(val)));
}
static int ui_ident(const char *s){ if(!(isalpha((unsigned char)*s) || *s == '_')) return 0; for(; *s; s++) if(!(isalnum((unsigned char)*s) || *s == '_')) return 0; return 1; }
static void ui_free(UW *w){ free(w->id); free(w->text); free(w->val); free(w->opts); free(w->syn); free(w->cur); }
static void do_ui(Stmt *x, Scope *sc){
  if(!win_ensure()) lerr("UI: the window is disabled (--no-window)");
  char op[32]; snprintf(op, sizeof op, "%s", hw_(x, 1)); for(char *c = op; *c; c++) *c = (char)tolower((unsigned char)*c);
  if(!strcmp(op, "clear")){
    pthread_mutex_lock(&WM); for(int i = 0; i < UI.n; i++) ui_free(&UI.w[i]); UI.n = 0; S.win.uver++; pthread_mutex_unlock(&WM); return;
  }
  int ty = -1; for(int i = 0; UWN[i]; i++) if(!strcmp(op, UWN[i])) ty = i;
  const char *id = og(x, "id"); static int auto_n; char autoid[24];
  if((!id || !*id) && (ty == UW_TITLE || ty == UW_SEP || ty == UW_BREAK)){ snprintf(autoid, sizeof autoid, "_w%d", ++auto_n); id = autoid; }
  if(!id || !ui_ident(id)) lerr("UI: a valid Id is missing, for example \"Id;button1\"");
  const char *lb0 = og(x, "label"); if(!lb0) lb0 = og(x, "text");
  if(!strcmp(op, "get")){                                  /* UI:Get Id;x [What;value|cursor|options] Into;v */
    const char *wh = og(x, "what"); Val r = Vu(); int found = 0;
    pthread_mutex_lock(&WM); UW *w = ui_find(id);
    if(w){
      found = 1;
      if(wh && !strcasecmp(wh, "cursor")){ int a[4] = {1, 1, 0, 0}; if(w->cur) sscanf(w->cur, "%d,%d,%d,%d", &a[0], &a[1], &a[2], &a[3]); r = Vl(); for(int i = 0; i < 4; i++) lpush(LP(r), Vn(a[i])); }
      else if(wh && !strcasecmp(wh, "options")){
        r = Vl(); const char *o = w->opts ? w->opts : ""; const char *b = o;
        if(*o) for(const char *q = o; ; q++) if(*q == '|' || !*q){ lpush(LP(r), Vsn(b, (int)(q - b))); b = q + 1; if(!*q) break; }
      } else if(ui_isstr(w->type)) r = Vs(w->val); else r = Vn(atof(w->val));
    }
    pthread_mutex_unlock(&WM);
    if(!found) lerr("UI: widget does not exist %s", id);
    into(x, r); return;
  }
  char *lb = fm(lb0 ? lb0 : "");
  if(!strcmp(op, "set")){
    UW *w = ui_find(id); if(!w){ free(lb); lerr("UI: widget does not exist %s", id); }
    const char *v = og(x, "value"), *tx = og(x, "text"), *oo = og(x, "options"), *sy = og(x, "syntax"), *gt = og(x, "goto"); if(!tx) tx = og(x, "label");
    char *ntx = tx ? fm(tx) : NULL, *nv = NULL, *nopt = oo ? fm(oo) : NULL, *nsy = sy ? fm(sy) : NULL; Val vv = Vu(); int hasv = 0;
    if(v && (ui_isvar(w->type) || w->type == UW_PROGRESS)){
      vv = ev(v); hasv = 1;
      if(w->type == UW_CHECK) nv = xs(truthy(vv) ? "1" : "0"); else nv = jstr(vv);
    }
    double nmn = w->mn, nmx = w->mx; if(og(x, "min")) nmn = od(x, "min", w->mn); if(og(x, "max")) nmx = od(x, "max", w->mx);
    int ngo = gt ? (int)evi(gt) : 0, nrows = og(x, "rows") ? (int)od(x, "rows", w->rows) : w->rows;
    pthread_mutex_lock(&WM);
    if(ntx){ free(w->text); w->text = ntx; } if(nv){ free(w->val); w->val = nv; }
    if(nopt){ free(w->opts); w->opts = nopt; } if(nsy){ free(w->syn); w->syn = nsy; }
    w->mn = nmn; w->mx = nmx; w->go = ngo; w->rows = nrows;
    w->rev++; S.win.uver++; pthread_mutex_unlock(&WM);
    if(hasv && ui_isvar(w->type)) dset((w->sc ? w->sc : sc)->v, id, vv); else vdrop(vv);
    free(lb); return;
  }
  if(ty < 0){ free(lb); lerr("UI: unknown widget: %s (Button, Label, Slider, Check, TextBox, TextArea, Dropdown, List, Progress, Title, Separator, Break, Set, Get, Clear)", hw_(x, 1)); }
  double mn = 0, mx = 100; char *val = xs(""), *opts = NULL, *syn = NULL; Val vv = Vu(); int rows = 0, cols = 0;
  if(ty == UW_SLIDER || ty == UW_PROGRESS){
    mn = od(x, "min", 0); mx = od(x, "max", 100); const char *v = og(x, "value");
    double d = v ? evd(v) : mn; vv = Vn(d); Buf b = {0}; fmtnum(&b, d); free(val); val = btake(&b);
  } else if(ty == UW_CHECK){
    const char *v = og(x, "value"); double d = v ? evd(v) : 0; vv = Vn(d); free(val); val = xs(d != 0 ? "1" : "0");
  } else if(ty == UW_TEXTBOX || ty == UW_TEXTAREA){
    char *v = os_(x, "value"); free(val); val = v ? v : xs(""); vv = Vs(val);
    if(ty == UW_TEXTAREA){ rows = (int)od(x, "rows", 16); if(rows < 3) rows = 3; if(rows > 80) rows = 80; cols = (int)od(x, "cols", 0); syn = os_(x, "syntax"); }
  } else if(ty == UW_DROPDOWN || ty == UW_LIST){
    opts = os_(x, "options"); if(!opts) opts = xs("");
    char *v = os_(x, "value"); if(!v || !*v){ free(v); const char *e = strchr(opts, '|'); v = e ? xsn(opts, (size_t)(e - opts)) : xs(opts); }
    free(val); val = v; vv = Vs(val); rows = (int)od(x, "rows", 8);
  }
  if(ty == UW_BUTTON && !*lb){ free(lb); lb = xs(id); }
  pthread_mutex_lock(&WM);
  UW *old = ui_find(id); if(old){ ui_free(old); memmove(old, old + 1, (size_t)(UI.w + UI.n - 1 - old) * sizeof(UW)); UI.n--; }
  if(UI.n == UI.cap){ UI.cap = UI.cap ? UI.cap * 2 : 16; UI.w = xr(UI.w, (size_t)UI.cap * sizeof(UW)); }
  UW *w = &UI.w[UI.n++]; memset(w, 0, sizeof *w); w->id = xs(id); w->text = lb; w->val = val; w->opts = opts; w->syn = syn; w->type = ty; w->mn = mn; w->mx = mx; w->rev = 1; w->sc = sc; w->rows = rows; w->cols = cols;
  S.win.uver++; pthread_mutex_unlock(&WM);
  scope_ref(sc);
  if(ui_isvar(ty)) dset(sc->v, id, vv); else vdrop(vv);
}
/*NW-BEGIN*/
/* ================================================================ v2.2: native window (no browser)
 * The window is drawn by the program itself: a software compositor renders the title bar, the UI widgets and the framebuffer into one 0xRRGGBB image,
 * and a tiny "backend" only has to (1) open a window or a screen, (2) show that image, (3) report keyboard / mouse events. The same compositor and the
 * same event logic serve every operating system; only the backends differ (X11 and Linux framebuffer + evdev here, Win32 below, "test" for the tests).
 * Keys, mouse and UI events reach the interpreter through win_events(): exactly the same text events the browser page sends, so programs behave the same. */
typedef struct { int t, x, y, b, mods; char key[24]; char txt[8]; } NEv;
enum { NE_KEY, NE_CHAR, NE_MOVE, NE_DOWN, NE_UP, NE_WHEEL, NE_RESIZE, NE_CLOSE, NE_EXPOSE };   /* NE_KEY: b=1 down / 0 up. NE_MOVE: b=button mask. NE_DOWN/NE_UP: b=button (0 left). NE_WHEEL: b=+1 down / -1 up */
enum { NM_SHIFT = 1, NM_CTRL = 2, NM_ALT = 4 };
typedef struct NBack {
  const char *name;
  int (*open)(int *w, int *h, const char *title);   /* may change w/h (a screen has its own size); 0 = could not */
  int (*poll)(NEv *e, int ms);                      /* 1 = event in *e; waits up to ms */
  void (*blit)(const uint32_t *px, int w, int h);
  void (*beep)(double f, double ms);
  void (*close)(void);
  int swcur;                                        /* no cursor of its own: the compositor draws one */
  int fastcur;                                      /* the backend moves the cursor itself, at once: a plain mouse move does not need a repaint right away */
} NBack;

/* 8x16 bitmap font, Latin-1 (U+0020..U+00FF). Glyphs rasterized from GNU Unifont (SIL OFL 1.1 / GPLv2+ with font-embedding exception), https://unifoundry.com/unifont/ */
static const unsigned char NW_FONT[224][16] = {
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x08,0x08,0x00,0x00},
{0x00,0x00,0x22,0x22,0x22,0x22,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x12,0x12,0x12,0x7e,0x24,0x24,0x7e,0x48,0x48,0x48,0x00,0x00},
{0x00,0x00,0x00,0x00,0x08,0x3e,0x49,0x48,0x38,0x0e,0x09,0x49,0x3e,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x31,0x4a,0x4a,0x34,0x08,0x08,0x16,0x29,0x29,0x46,0x00,0x00},
{0x00,0x00,0x00,0x00,0x1c,0x22,0x22,0x14,0x18,0x29,0x45,0x42,0x46,0x39,0x00,0x00},{0x00,0x00,0x08,0x08,0x08,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x04,0x08,0x08,0x10,0x10,0x10,0x10,0x10,0x10,0x08,0x08,0x04,0x00},{0x00,0x00,0x00,0x20,0x10,0x10,0x08,0x08,0x08,0x08,0x08,0x08,0x10,0x10,0x20,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x49,0x2a,0x1c,0x2a,0x49,0x08,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x7f,0x08,0x08,0x08,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x08,0x08,0x10},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00},{0x00,0x00,0x00,0x00,0x02,0x02,0x04,0x08,0x08,0x10,0x10,0x20,0x40,0x40,0x00,0x00},
{0x00,0x00,0x00,0x00,0x18,0x24,0x42,0x46,0x4a,0x52,0x62,0x42,0x24,0x18,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x18,0x28,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x02,0x0c,0x10,0x20,0x40,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x02,0x1c,0x02,0x02,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x04,0x0c,0x14,0x24,0x44,0x44,0x7e,0x04,0x04,0x04,0x00,0x00},{0x00,0x00,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x02,0x02,0x02,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x1c,0x20,0x40,0x40,0x7c,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x7e,0x02,0x02,0x04,0x04,0x04,0x08,0x08,0x08,0x08,0x00,0x00},
{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x3c,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x3e,0x02,0x02,0x02,0x04,0x38,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x18,0x08,0x08,0x10,0x00},
{0x00,0x00,0x00,0x00,0x00,0x02,0x04,0x08,0x10,0x20,0x10,0x08,0x04,0x02,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7e,0x00,0x00,0x00,0x7e,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x40,0x20,0x10,0x08,0x04,0x08,0x10,0x20,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x02,0x04,0x08,0x08,0x00,0x08,0x08,0x00,0x00},
{0x00,0x00,0x00,0x00,0x1c,0x22,0x4a,0x56,0x52,0x52,0x52,0x4e,0x20,0x1e,0x00,0x00},{0x00,0x00,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},
{0x00,0x00,0x00,0x00,0x7c,0x42,0x42,0x42,0x7c,0x42,0x42,0x42,0x42,0x7c,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x40,0x40,0x40,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x78,0x44,0x42,0x42,0x42,0x42,0x42,0x42,0x44,0x78,0x00,0x00},{0x00,0x00,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},
{0x00,0x00,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x40,0x4e,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x00,0x00,0x00,0x00,0x1f,0x04,0x04,0x04,0x04,0x04,0x04,0x44,0x44,0x38,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x44,0x48,0x50,0x60,0x60,0x50,0x48,0x44,0x42,0x00,0x00},
{0x00,0x00,0x00,0x00,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x42,0x66,0x66,0x5a,0x5a,0x42,0x42,0x42,0x42,0x00,0x00},
{0x00,0x00,0x00,0x00,0x42,0x62,0x62,0x52,0x52,0x4a,0x4a,0x46,0x46,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x7c,0x42,0x42,0x42,0x7c,0x40,0x40,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x5a,0x66,0x3c,0x03,0x00},
{0x00,0x00,0x00,0x00,0x7c,0x42,0x42,0x42,0x7c,0x48,0x44,0x44,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x30,0x0c,0x02,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x7f,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x41,0x41,0x41,0x22,0x22,0x22,0x14,0x14,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x5a,0x5a,0x66,0x66,0x42,0x42,0x00,0x00},
{0x00,0x00,0x00,0x00,0x42,0x42,0x24,0x24,0x18,0x18,0x24,0x24,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x41,0x41,0x22,0x22,0x14,0x08,0x08,0x08,0x08,0x08,0x00,0x00},
{0x00,0x00,0x00,0x00,0x7e,0x02,0x02,0x04,0x08,0x10,0x20,0x40,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x0e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x0e,0x00},
{0x00,0x00,0x00,0x00,0x40,0x40,0x20,0x10,0x10,0x08,0x08,0x04,0x02,0x02,0x00,0x00},{0x00,0x00,0x00,0x70,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x70,0x00},
{0x00,0x00,0x18,0x24,0x42,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7f,0x00},
{0x00,0x20,0x10,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x00,0x40,0x40,0x40,0x5c,0x62,0x42,0x42,0x42,0x42,0x62,0x5c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x40,0x40,0x40,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x02,0x02,0x02,0x3a,0x46,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x0c,0x10,0x10,0x10,0x7c,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x02,0x3a,0x44,0x44,0x44,0x38,0x20,0x3c,0x42,0x42,0x3c},
{0x00,0x00,0x00,0x40,0x40,0x40,0x5c,0x62,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x08,0x08,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x00,0x00,0x00,0x04,0x04,0x00,0x0c,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x48,0x30},{0x00,0x00,0x00,0x40,0x40,0x40,0x44,0x48,0x50,0x60,0x50,0x48,0x44,0x42,0x00,0x00},
{0x00,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x76,0x49,0x49,0x49,0x49,0x49,0x49,0x49,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x5c,0x62,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x5c,0x62,0x42,0x42,0x42,0x42,0x62,0x5c,0x40,0x40},{0x00,0x00,0x00,0x00,0x00,0x00,0x3a,0x46,0x42,0x42,0x42,0x42,0x46,0x3a,0x02,0x02},
{0x00,0x00,0x00,0x00,0x00,0x00,0x5c,0x62,0x42,0x40,0x40,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x30,0x0c,0x02,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x00,0x00,0x10,0x10,0x10,0x7c,0x10,0x10,0x10,0x10,0x10,0x0c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x24,0x24,0x24,0x18,0x18,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x41,0x49,0x49,0x49,0x49,0x49,0x49,0x36,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x24,0x18,0x18,0x24,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x26,0x1a,0x02,0x02,0x3c},
{0x00,0x00,0x00,0x00,0x00,0x00,0x7e,0x02,0x04,0x08,0x10,0x20,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x0c,0x10,0x10,0x08,0x08,0x10,0x20,0x10,0x08,0x08,0x10,0x10,0x0c},
{0x00,0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08},{0x00,0x00,0x00,0x30,0x08,0x08,0x10,0x10,0x08,0x04,0x08,0x10,0x10,0x08,0x08,0x30},
{0x00,0x00,0x00,0x31,0x49,0x46,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x08,0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x00},
{0x00,0x00,0x00,0x00,0x08,0x08,0x3e,0x49,0x48,0x48,0x49,0x3e,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x0e,0x10,0x10,0x10,0x7c,0x10,0x10,0x10,0x3e,0x61,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x42,0x3c,0x24,0x42,0x42,0x24,0x3c,0x42,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x41,0x22,0x14,0x08,0x7f,0x08,0x7f,0x08,0x08,0x08,0x00,0x00},
{0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x08,0x00,0x00,0x08,0x08,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x3c,0x42,0x42,0x3c,0x02,0x42,0x3c,0x00,0x00},
{0x24,0x24,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x99,0xa5,0xa1,0xa1,0xa5,0x99,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x1c,0x02,0x1e,0x22,0x1e,0x00,0x3e,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x12,0x12,0x24,0x24,0x48,0x24,0x24,0x12,0x12,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7e,0x02,0x02,0x02,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x3c,0x42,0xb9,0xa5,0xa5,0xb9,0xa9,0xa5,0x42,0x3c,0x00,0x00},{0x00,0x00,0x7e,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x18,0x24,0x24,0x18,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x7f,0x08,0x08,0x08,0x00,0x7f,0x00,0x00,0x00},
{0x00,0x00,0x00,0x38,0x44,0x04,0x18,0x20,0x40,0x7c,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x38,0x44,0x04,0x38,0x04,0x44,0x38,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x04,0x08,0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x66,0x59,0x40,0x80},
{0x00,0x00,0x00,0x00,0x3f,0x7a,0x7a,0x7a,0x3a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x30},{0x00,0x00,0x00,0x10,0x30,0x50,0x10,0x10,0x10,0x7c,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x1c,0x22,0x22,0x22,0x1c,0x00,0x3e,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x48,0x48,0x24,0x24,0x12,0x24,0x24,0x48,0x48,0x00,0x00},
{0x00,0x00,0x00,0x00,0x22,0x62,0x24,0x28,0x28,0x12,0x16,0x2a,0x4e,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x22,0x62,0x24,0x28,0x28,0x14,0x1a,0x22,0x44,0x4e,0x00,0x00},
{0x00,0x00,0x00,0x00,0x62,0x12,0x24,0x18,0x68,0x12,0x16,0x2a,0x4e,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x10,0x10,0x00,0x10,0x10,0x20,0x40,0x42,0x42,0x3c,0x00,0x00},
{0x30,0x0c,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},{0x0c,0x30,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},
{0x18,0x24,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},{0x32,0x4c,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},
{0x24,0x24,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},{0x18,0x24,0x18,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},
{0x00,0x00,0x00,0x00,0x1f,0x28,0x48,0x48,0x7f,0x48,0x48,0x48,0x48,0x4f,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x40,0x40,0x40,0x42,0x42,0x3c,0x08,0x30},
{0x30,0x0c,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},{0x0c,0x30,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},
{0x18,0x24,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},{0x24,0x24,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},
{0x18,0x06,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x0c,0x30,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x18,0x24,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x24,0x24,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x00,0x00,0x00,0x00,0x78,0x44,0x42,0x42,0xf2,0x42,0x42,0x42,0x44,0x78,0x00,0x00},{0x32,0x4c,0x00,0x00,0x42,0x62,0x62,0x52,0x52,0x4a,0x4a,0x46,0x46,0x42,0x00,0x00},
{0x30,0x0c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x0c,0x30,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x18,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x32,0x4c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x24,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x24,0x18,0x24,0x42,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x02,0x3a,0x44,0x46,0x4a,0x4a,0x52,0x52,0x62,0x22,0x5c,0x40,0x00},{0x30,0x0c,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x0c,0x30,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x18,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x24,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x0c,0x30,0x00,0x00,0x41,0x41,0x22,0x22,0x14,0x08,0x08,0x08,0x08,0x08,0x00,0x00},
{0x00,0x00,0x00,0x40,0x40,0x78,0x44,0x42,0x42,0x44,0x78,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x38,0x44,0x44,0x48,0x58,0x44,0x42,0x42,0x52,0x4c,0x00,0x00},
{0x00,0x00,0x30,0x0c,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x18,0x24,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x32,0x4c,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x24,0x24,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x18,0x24,0x18,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x3e,0x49,0x09,0x3f,0x48,0x48,0x49,0x3e,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x40,0x40,0x40,0x42,0x3c,0x08,0x30},
{0x00,0x00,0x30,0x0c,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x18,0x24,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},{0x00,0x00,0x24,0x24,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x30,0x0c,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x00,0x00,0x18,0x24,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x00,0x00,0x24,0x24,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},
{0x00,0x00,0x32,0x0c,0x14,0x22,0x02,0x3e,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x32,0x4c,0x00,0x00,0x5c,0x62,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00},
{0x00,0x00,0x30,0x0c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x18,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x32,0x4c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},
{0x00,0x00,0x24,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x00,0x00,0x7e,0x00,0x00,0x18,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x02,0x3c,0x46,0x4a,0x4a,0x52,0x52,0x62,0x3c,0x40,0x00},{0x00,0x00,0x30,0x0c,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x0c,0x30,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x18,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},
{0x00,0x00,0x24,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x26,0x1a,0x02,0x02,0x3c},
{0x00,0x00,0x00,0x40,0x40,0x40,0x5c,0x62,0x42,0x42,0x42,0x42,0x62,0x5c,0x40,0x40},{0x00,0x00,0x24,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x26,0x1a,0x02,0x02,0x3c},
};

#define NC_BG 0x10151c
#define NC_FG 0xe6edf3
#define NC_MUT 0x8b98a5
#define NC_ACC 0x4ade80
#define NC_PNL 0x18202a
#define NC_BD 0x2a3644
#define NC_SEL 0x2f4f7f
static uint32_t *NP; static int NW_W, NW_H;
static int nc_x0, nc_y0, nc_x1, nc_y1;
static void nc_clip(int x0, int y0, int x1, int y1){ nc_x0 = x0 < 0 ? 0 : x0; nc_y0 = y0 < 0 ? 0 : y0; nc_x1 = x1 > NW_W ? NW_W : x1; nc_y1 = y1 > NW_H ? NW_H : y1; }
static void nc_rect(int x, int y, int w, int h, uint32_t c){
  int x1 = x + w, y1 = y + h; if(x < nc_x0) x = nc_x0; if(y < nc_y0) y = nc_y0; if(x1 > nc_x1) x1 = nc_x1; if(y1 > nc_y1) y1 = nc_y1;
  for(int j = y; j < y1; j++){ uint32_t *r = NP + (size_t)j * NW_W; for(int i = x; i < x1; i++) r[i] = c; }
}
static void nc_shape(int x, int y, int w, int h, uint32_t c){ if(w < 6 || h < 6){ nc_rect(x, y, w, h, c); return; } nc_rect(x + 2, y, w - 4, h, c); nc_rect(x, y + 2, w, h - 4, c); nc_rect(x + 1, y + 1, w - 2, h - 2, c); }
static void nc_rbox(int x, int y, int w, int h, uint32_t fill, uint32_t border){ nc_shape(x, y, w, h, border); nc_shape(x + 1, y + 1, w - 2, h - 2, fill); }
static unsigned u8next(const char **p){
  const unsigned char *s = (const unsigned char *)*p; unsigned c = *s++;
  if(c >= 0x80){ int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0; unsigned cp = n == 3 ? c & 7 : n == 2 ? c & 15 : n == 1 ? c & 31 : c; for(int i = 0; i < n && (*s & 0xc0) == 0x80; i++) cp = (cp << 6) | (*s++ & 63); c = n ? cp : 0xfffd; }
  *p = (const char *)s; return c;
}
static void nc_glyph(int x, int y, unsigned cp, uint32_t c){
  if(cp == 0xa0 || cp == ' ') return;
  if(cp < 0x20 || cp > 0xff || (cp >= 0x7f && cp < 0xa0)) cp = '?';
  const unsigned char *g = NW_FONT[cp - 0x20];
  for(int j = 0; j < 16; j++){
    int yy = y + j; if(yy < nc_y0 || yy >= nc_y1 || !g[j]) continue; uint32_t *r = NP + (size_t)yy * NW_W;
    for(int i = 0; i < 8; i++) if(g[j] & (0x80 >> i)){ int xx = x + i; if(xx >= nc_x0 && xx < nc_x1) r[xx] = c; }
  }
}
static int nc_text(int x, int y, const char *s, uint32_t c, int bold){
  while(*s){ unsigned cp = u8next(&s); if(cp == '\t') cp = ' '; nc_glyph(x, y, cp, c); if(bold) nc_glyph(x + 1, y, cp, c); x += 8; }
  return x;
}
static int nc_tw(const char *s){ int n = 0; while(*s){ u8next(&s); n++; } return n * 8; }

/* ---- widget state: mirrors UI[] (the interpreter's list) plus what only the window knows (cursor, scroll, layout) ---- */
typedef struct {
  char *id, *text, *val, *opts, *syn; int t; double mn, mx; int rows, cols; unsigned rev;
  int x, y, w, h, bx, by, bw, bh, lw;       /* layout in panel coordinates (before scrolling); b* = the interactive control */
  int cur, anc, want, sy, sx, chg, moved, rep; double dirty;
} NWd;
static NWd *NWL; static int NWN; static unsigned nw_uver_seen;
static struct {
  NBack *back; int up, bar; unsigned char *fr; int fw, fh; unsigned fver; int frdirty;
  int mx, my, btns, cap, capw; char fid[64], pid[64]; int hot; int panel_h, content_h, scroll; double blink; int ox, oy, sc, dw, dh;
  char *clip; double last_shot;
} NS;
#define NBAR (NS.bar)   /* height of the top bar (title + START); 0 in kiosk mode (init, --kiosk, LOGL_NW_KIOSK=1) */
#define NPAD 10
#define NGAP 10

static NWd *nw_byid(const char *id){ for(int i = 0; i < NWN; i++) if(NWL[i].id && !strcmp(NWL[i].id, id)) return &NWL[i]; return NULL; }
static int nw_textual(NWd *w){ return w && (w->t == UW_TEXTBOX || w->t == UW_TEXTAREA); }
static void nw_free1(NWd *w){ free(w->id); free(w->text); free(w->val); free(w->opts); free(w->syn); }
/* ---- text editing helpers (UTF-8 aware, lines separated by \n, tabs count as 4-column stops) ---- */
static int ed_prev(const char *s, int p){ if(p <= 0) return 0; p--; while(p > 0 && ((unsigned char)s[p] & 0xc0) == 0x80) p--; return p; }
static int ed_next(const char *s, int p){ if(!s[p]) return p; p++; while(s[p] && ((unsigned char)s[p] & 0xc0) == 0x80) p++; return p; }
static int ed_ls(const char *s, int p){ while(p > 0 && s[p - 1] != '\n') p--; return p; }
static int ed_le(const char *s, int p){ while(s[p] && s[p] != '\n') p++; return p; }
static int ed_col(const char *s, int p){ int c = 0; for(int i = ed_ls(s, p); i < p; i = ed_next(s, i)) c = s[i] == '\t' ? (c / 4 + 1) * 4 : c + 1; return c; }
static int ed_atcol(const char *s, int ls, int col){ int c = 0, i = ls; while(s[i] && s[i] != '\n' && c < col){ c = s[i] == '\t' ? (c / 4 + 1) * 4 : c + 1; i = ed_next(s, i); } return i; }
static int ed_row(const char *s, int p){ int r = 0; for(int i = 0; i < p; i++) if(s[i] == '\n') r++; return r; }
static int ed_rowstart(const char *s, int r){ int p = 0; while(r > 0 && s[p]){ if(s[p] == '\n') r--; p++; } return p; }
static int ed_rows(const char *s){ int r = 1; for(; *s; s++) if(*s == '\n') r++; return r; }
static int ed_chars(const char *s, int p){ int n = 0; for(int i = 0; i < p && s[i]; i = ed_next(s, i)) n++; return n; }

static void nw_enc(char *o, size_t cap, const char *s){   /* percent-encode (like encodeURIComponent) text sent inside the comma/semicolon separated event string */
  size_t n = 0; for(; *s && n + 4 < cap; s++){ unsigned char c = (unsigned char)*s; if(isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o[n++] = (char)c; else n += (size_t)snprintf(o + n, cap - n, "%%%02X", c); }
  o[n] = 0;
}
static void nw_post(const char *s){ char b[1200]; snprintf(b, sizeof b, "%s", s); win_events(b); }
static void nw_post_key(const char *sub, const char *key){ char k[100], b[160]; nw_enc(k, sizeof k, key); snprintf(b, sizeof b, "k,%s,%s", sub, k); nw_post(b); }
static void nw_post_ui(const char *sub, const char *id, const char *val){ char k[600], b[900]; nw_enc(k, sizeof k, val ? val : ""); snprintf(b, sizeof b, "u,%s,%s,%s", sub, id, k); nw_post(b); }
static void nw_report_cursor(NWd *w){
  if(w->t != UW_TEXTAREA) return; const char *s = w->val; int p = w->cur, a = w->anc; if(a < p){ int t = a; a = p; p = t; }
  char b[160], v[100]; snprintf(v, sizeof v, "%d,%d,%d,%d", ed_row(s, w->cur) + 1, ed_chars(s + ed_ls(s, w->cur), w->cur - ed_ls(s, w->cur)) + 1, ed_chars(s, p), ed_chars(s, a));
  nw_enc(b, sizeof b, v); char m[300]; snprintf(m, sizeof m, "u,cursor,%s,%s", w->id, b); nw_post(m);
}
static void nw_flush(NWd *w){ if(w->t == UW_TEXTAREA && w->chg){ w->chg = 0; w->dirty = 0; ui_put(w->id, w->val, strlen(w->val)); } }
static void ed_rep(NWd *w, int a, int b, const char *ins, int n){
  int len = (int)strlen(w->val); if(a < 0) a = 0; if(b > len) b = len; if(a > b){ int t = a; a = b; b = t; }
  char *nv = xm((size_t)(len - (b - a) + n + 1)); memcpy(nv, w->val, (size_t)a); memcpy(nv + a, ins, (size_t)n); memcpy(nv + a + n, w->val + b, (size_t)(len - b + 1));
  free(w->val); w->val = nv; w->cur = w->anc = a + n; w->want = -1; w->chg = 1; w->dirty = now();
  if(w->t == UW_TEXTBOX){ nw_post_ui("input", w->id, w->val); w->chg = 0; }
}
static void nw_see(NWd *w){   /* scroll so that the caret is visible */
  if(w->t != UW_TEXTAREA) return; const char *s = w->val; int r = ed_row(s, w->cur), c = ed_col(s, w->cur), vc = w->cols > 0 ? w->cols : (w->bw - 60) / 8;
  if(r < w->sy) w->sy = r; if(r >= w->sy + w->rows) w->sy = r - w->rows + 1; if(w->sy < 0) w->sy = 0;
  if(c < w->sx) w->sx = c; if(vc > 4 && c >= w->sx + vc - 1) w->sx = c - vc + 2; if(w->sx < 0) w->sx = 0;
}
static void nw_move(NWd *w, int p, int keepsel){ w->cur = p; if(!keepsel) w->anc = p; nw_see(w); NS.blink = now(); nw_report_cursor(w); }
static void nw_clipset(const char *s, int n){ free(NS.clip); NS.clip = xsn(s, (size_t)n); }

/* returns 1 when the key was consumed by the focused text widget */
static int ed_key(NWd *w, const NEv *e){
  int sh = (e->mods & NM_SHIFT) != 0, ct = (e->mods & NM_CTRL) != 0, multi = w->t == UW_TEXTAREA; const char *k = e->key; const char *s = w->val;
  int p = w->cur, s0 = w->cur < w->anc ? w->cur : w->anc, s1 = w->cur < w->anc ? w->anc : w->cur, len = (int)strlen(s), sel = s0 != s1;
  if(multi && ((ct && k[0] && !k[1] && strchr("sonfrSONFR", k[0])) || !strcmp(k, "F5"))){
    nw_flush(w); char nm[24]; if(!strcmp(k, "F5")) snprintf(nm, sizeof nm, "F5"); else snprintf(nm, sizeof nm, "Ctrl+%c", toupper((unsigned char)k[0])); nw_post_key("down", nm); return 1;
  }
  if(ct && (k[0] == 'a' || k[0] == 'A') && !k[1]){ w->anc = 0; w->cur = len; nw_see(w); nw_report_cursor(w); return 1; }
  if(ct && (k[0] == 'c' || k[0] == 'C') && !k[1]){ if(sel) nw_clipset(s + s0, s1 - s0); return 1; }
  if(ct && (k[0] == 'x' || k[0] == 'X') && !k[1]){ if(sel){ nw_clipset(s + s0, s1 - s0); ed_rep(w, s0, s1, "", 0); nw_see(w); nw_report_cursor(w); } return 1; }
  if(ct && (k[0] == 'v' || k[0] == 'V') && !k[1]){ if(NS.clip){ ed_rep(w, s0, s1, NS.clip, (int)strlen(NS.clip)); nw_see(w); nw_report_cursor(w); } return 1; }
  if(!strcmp(k, "Backspace")){ if(sel) ed_rep(w, s0, s1, "", 0); else if(p > 0) ed_rep(w, ed_prev(s, p), p, "", 0); nw_see(w); nw_report_cursor(w); return 1; }
  if(!strcmp(k, "Delete")){ if(sel) ed_rep(w, s0, s1, "", 0); else if(p < len) ed_rep(w, p, ed_next(s, p), "", 0); nw_see(w); nw_report_cursor(w); return 1; }
  if(!strcmp(k, "ArrowLeft")){ nw_move(w, (sel && !sh) ? s0 : ed_prev(s, p), sh); w->want = -1; return 1; }
  if(!strcmp(k, "ArrowRight")){ nw_move(w, (sel && !sh) ? s1 : ed_next(s, p), sh); w->want = -1; return 1; }
  if(!strcmp(k, "Home")){ nw_move(w, (ct || !multi) ? 0 : ed_ls(s, p), sh); w->want = -1; return 1; }
  if(!strcmp(k, "End")){ nw_move(w, (ct || !multi) ? len : ed_le(s, p), sh); w->want = -1; return 1; }
  if(multi && (!strcmp(k, "ArrowUp") || !strcmp(k, "ArrowDown") || !strcmp(k, "PageUp") || !strcmp(k, "PageDown"))){
    int n = k[5] == 'U' || k[4] == 'U' ? -1 : 1, steps = k[0] == 'P' ? (w->rows > 1 ? w->rows - 1 : 1) : 1, col = w->want >= 0 ? w->want : ed_col(s, p);
    int r = ed_row(s, p) + n * steps, tot = ed_rows(s); if(r < 0){ nw_move(w, 0, sh); w->want = col; return 1; } if(r >= tot){ nw_move(w, len, sh); w->want = col; return 1; }
    nw_move(w, ed_atcol(s, ed_rowstart(s, r), col), sh); w->want = col; return 1;
  }
  if(!strcmp(k, "Enter") && multi){
    int ls = ed_ls(s, s0); char ind[80]; int ni = 0; while(ni < 70 && (s[ls + ni] == ' ' || s[ls + ni] == '\t') && ls + ni < s0){ ind[ni] = s[ls + ni]; ni++; }
    int q = s0; while(q > ls && (s[q - 1] == ' ' || s[q - 1] == '\t')) q--;
    char ins[100]; int n = 0; ins[n++] = '\n'; memcpy(ins + n, ind, (size_t)ni); n += ni; if(q > ls && s[q - 1] == '{'){ memcpy(ins + n, "    ", 4); n += 4; }
    ed_rep(w, s0, s1, ins, n); nw_see(w); nw_report_cursor(w); return 1;
  }
  if(!strcmp(k, "Tab") && multi){
    if(!sel && !sh){ ed_rep(w, s0, s1, "    ", 4); nw_see(w); nw_report_cursor(w); return 1; }
    int ls = ed_ls(s, s0), le = ed_le(s, s1); Buf b = {0};
    for(int i = ls; ; ){
      int e2 = ed_le(s, i); const char *lp = s + i; int ll = e2 - i;
      if(sh){ int d = 0; if(ll && lp[0] == '\t') d = 1; else while(d < 4 && d < ll && lp[d] == ' ') d++; bcat(&b, lp + d, ll - d); }
      else { bcat(&b, "    ", 4); bcat(&b, lp, ll); }
      if(e2 >= le) break; bcat(&b, "\n", 1); i = e2 + 1;
    }
    int nl = b.n; char *tmp = xsn(b.s, (size_t)nl); free(b.s); ed_rep(w, ls, le, tmp, nl); free(tmp); w->anc = ls; w->cur = ls + nl; nw_see(w); nw_report_cursor(w); return 1;
  }
  return 0;
}
static void ed_char(NWd *w, const char *txt){
  int s0 = w->cur < w->anc ? w->cur : w->anc, s1 = w->cur < w->anc ? w->anc : w->cur; if(w->t == UW_TEXTBOX && (txt[0] == '\n' || txt[0] == '\r')) return;
  ed_rep(w, s0, s1, txt, (int)strlen(txt)); nw_see(w); nw_report_cursor(w);
}

/* ---- syntax colors for TextArea (same rules as the page: comment, string, <header>, first word of the line, number, braces) ---- */
static void syn_line(const char *s, int n, unsigned char *col){
  int i = 0; memset(col, 0, (size_t)n + 1);
  while(i < n){
    if(s[i] == '/' && i + 1 < n && s[i + 1] == '/'){ memset(col + i, 1, (size_t)(n - i)); break; }
    if(s[i] == '"'){ int j = i + 1; while(j < n && s[j] != '"'){ if(s[j] == '\\' && j + 1 < n) j++; j++; } if(j < n) j++; memset(col + i, 2, (size_t)(j - i)); i = j; continue; }
    if(i == 0){
      int j = 0; while(j < n && isspace((unsigned char)s[j])) j++;
      if(j < n && s[j] == '<'){ int k = j + 1; while(k < n && s[k] != '>') k++; if(k < n){ memset(col, 3, (size_t)(k + 1)); i = k + 1; continue; } }
      int q = j; if(q < n && s[q] == '#'){ int z = q + 1; if(z + 1 < n && s[z] == '+' && s[z + 1] == '+') z += 2; else if(z < n && (s[z] == '+' || s[z] == '-')) z++; if(z <= n){ while(z < n && isspace((unsigned char)s[z])) z++; q = z; } }
      if(q < n && (isalpha((unsigned char)s[q]) || s[q] == '_')){ while(q < n && (isalnum((unsigned char)s[q]) || s[q] == '_' || s[q] == ':')) q++; memset(col, 4, (size_t)q); i = q; continue; }
    }
    if(isdigit((unsigned char)s[i]) && (i == 0 || !(isalnum((unsigned char)s[i - 1]) || s[i - 1] == '_'))){
      int j = i; while(j < n && isdigit((unsigned char)s[j])) j++; int e = j;
      if(j + 1 < n && s[j] == '.' && isdigit((unsigned char)s[j + 1])){ int k = j + 1; while(k < n && isdigit((unsigned char)s[k])) k++; if(k >= n || !(isalnum((unsigned char)s[k]) || s[k] == '_')) e = k; }
      if(e >= n || !(isalnum((unsigned char)s[e]) || s[e] == '_')){ memset(col + i, 5, (size_t)(e - i)); i = e; continue; }
    }
    if(strchr("{}()", s[i]) && s[i]){ col[i] = 6; }
    i++;
  }
}
static uint32_t nw_tokcol(int k){ static const uint32_t c[] = {NC_FG, 0x6a9955, 0xd19a66, 0xc678dd, 0x4ade80, 0x56b6c2, NC_MUT}; return c[k]; }

/* ---- sync with the interpreter's UI list (kept by id so that cursor / scroll survive a UI:Set) ---- */
static void nw_goto(NWd *w, int line){
  const char *s = w->val; int tot = ed_rows(s); if(line > tot) line = tot; if(line < 1) line = 1;
  int a = ed_rowstart(s, line - 1); w->anc = a; w->cur = ed_le(s, a); w->sy = line - 1 - w->rows / 2; if(w->sy < 0) w->sy = 0; nw_see(w); w->rep = 1;
}
static int nw_sync(void){
  int changed = 0; pthread_mutex_lock(&WM);
  if(nw_uver_seen != S.win.uver){
    nw_uver_seen = S.win.uver; changed = 1; NWd *old = NWL; int on = NWN; NWL = calloc((size_t)UI.n + 1, sizeof(NWd)); NWN = UI.n;
    for(int i = 0; i < UI.n; i++){
      UW *w = &UI.w[i]; NWd *d = &NWL[i], *o = NULL;
      for(int j = 0; j < on; j++) if(old[j].id && !old[j].moved && !strcmp(old[j].id, w->id) && old[j].t == w->type){ o = &old[j]; break; }
      int fresh = !o || o->rev != w->rev;
      if(o){ *d = *o; o->moved = 1; } else { d->id = xs(w->id); d->t = w->type; d->want = -1; }
      d->mn = w->mn; d->mx = w->mx; d->rows = w->rows; d->cols = w->cols;
      if(fresh){
        free(d->text); free(d->val); free(d->opts); free(d->syn);
        d->text = xs(w->text ? w->text : ""); d->val = xs(w->val ? w->val : ""); d->opts = xs(w->opts ? w->opts : ""); d->syn = xs(w->syn ? w->syn : ""); d->rev = w->rev;
        int l = (int)strlen(d->val); if(d->cur > l) d->cur = l; if(d->anc > l) d->anc = l; d->chg = 0;
        if(d->t == UW_TEXTAREA && w->go > 0) nw_goto(d, w->go);
      }
    }
    for(int j = 0; j < on; j++) if(!old[j].moved) nw_free1(&old[j]);
    free(old);
  }
  pthread_mutex_unlock(&WM);
  for(int i = 0; i < NWN; i++) if(NWL[i].rep){ NWL[i].rep = 0; nw_report_cursor(&NWL[i]); }   /* outside the lock: it posts events */
  return changed;
}

/* ---- layout (panel coordinates; the panel starts under the title bar) ---- */
static int nw_nopts(const char *o){ int n = 0; if(*o){ n = 1; for(; *o; o++) if(*o == '|') n++; } return n; }
static const char *nw_opt(const char *o, int i, char *buf, int cap){ const char *b = o; int k = 0; for(const char *q = o; ; q++) if(*q == '|' || !*q){ if(k == i){ int n = (int)(q - b); if(n >= cap) n = cap - 1; memcpy(buf, b, (size_t)n); buf[n] = 0; return buf; } k++; b = q + 1; if(!*q) break; } buf[0] = 0; return buf; }
static int nw_optw(const char *o){ int m = 0; char b[128]; for(int i = 0, n = nw_nopts(o); i < n; i++){ int w = nc_tw(nw_opt(o, i, b, sizeof b)); if(w > m) m = w; } return m; }
static void nw_measure(NWd *d, int W, int *fullrow){
  *fullrow = 0; int lw = d->text && *d->text ? nc_tw(d->text) : 0; d->lw = lw; int lg = lw ? 8 : 0;
  switch(d->t){
  case UW_BUTTON: d->w = lw + 24; d->h = 28; d->bx = 0; d->by = 0; d->bw = d->w; d->bh = d->h; break;
  case UW_LABEL: d->w = lw; d->h = 16; d->bw = d->bh = 0; break;
  case UW_TITLE: d->w = W - 2 * NPAD; d->h = 22; *fullrow = 1; d->bw = d->bh = 0; break;
  case UW_SEP: d->w = W - 2 * NPAD; d->h = 1; *fullrow = 1; d->bw = d->bh = 0; break;
  case UW_BREAK: d->w = 0; d->h = 0; *fullrow = 2; d->bw = d->bh = 0; break;
  case UW_SLIDER: d->bx = lw + lg; d->bw = 150; d->bh = 20; d->by = 0; d->w = d->bx + d->bw; d->h = 24; break;
  case UW_CHECK: d->bx = 0; d->bw = 16; d->bh = 16; d->by = 4; d->w = 16 + lg + lw; d->h = 24; break;
  case UW_TEXTBOX: d->bx = lw + lg; d->bw = 200; d->bh = 28; d->by = 0; d->w = d->bx + d->bw; d->h = 28; break;
  case UW_DROPDOWN: { int cw = nw_optw(d->opts) + 40; if(cw < 110) cw = 110; d->bx = lw + lg; d->bw = cw; d->bh = 28; d->by = 0; d->w = d->bx + cw; d->h = 28; break; }
  case UW_LIST: { int cw = nw_optw(d->opts) + 28; if(cw < 160) cw = 160; int r = d->rows > 1 ? d->rows : 8; d->bx = lw + lg; d->bw = cw; d->bh = r * 16 + 8; d->by = 0; d->w = d->bx + cw; d->h = d->bh; break; }
  case UW_PROGRESS: d->bx = lw + lg; d->bw = 170; d->bh = 14; d->by = 5; d->w = d->bx + d->bw; d->h = 24; break;
  case UW_TEXTAREA: {
    int cap = lw ? 20 : 0, r = d->rows > 2 ? d->rows : 16; d->rows = r; *fullrow = 1;
    d->w = d->cols > 0 ? (d->cols + 6) * 8 + 8 : W - 2 * NPAD; if(d->w > W - 2 * NPAD) d->w = W - 2 * NPAD; if(d->w < 120) d->w = 120;
    d->bx = 0; d->by = cap; d->bw = d->w; d->bh = r * 16 + 12; d->h = cap + d->bh; break;
  }
  }
}
static void nw_flushrow(int rs, int upto, int *y, int *rowh){
  for(int q = rs; q < upto; q++) NWL[q].y = *y + (NWL[q].t == UW_LIST ? 0 : (*rowh - NWL[q].h) / 2);
  *y += *rowh + NGAP; *rowh = 0;
}
static void nw_layout(int W){
  int x = NPAD, y = NPAD, rowh = 0, rs = 0;
  for(int i = 0; i < NWN; i++){
    NWd *d = &NWL[i]; int full; nw_measure(d, W, &full);
    if(full){                                        /* Title, Separator, TextArea (own row) and Break (ends the row) */
      if(i > rs){ nw_flushrow(rs, i, &y, &rowh); }
      x = NPAD; rs = i + 1; d->x = NPAD; d->y = y; if(full == 1) y += d->h + NGAP; continue;
    }
    if(x > NPAD && x + d->w > W - NPAD){ nw_flushrow(rs, i, &y, &rowh); x = NPAD; rs = i; }
    d->x = x; x += d->w + NGAP; if(d->h > rowh) rowh = d->h;
  }
  if(rs < NWN) nw_flushrow(rs, NWN, &y, &rowh);
  NS.content_h = NWN ? y - NGAP + NPAD : 0;
}

/* ---- drawing ---- */
static void nw_draw_edit(NWd *d, int ox, int oy, int focused){
  const char *s = d->val; int bx = ox + d->bx, by = oy + d->by, bw = d->bw, bh = d->bh; int syn = d->syn && d->syn[0];
  nc_rbox(bx, by, bw, bh, NC_PNL, focused ? NC_ACC : NC_BD);
  int nl = ed_rows(s), gd = 3; for(int t = nl; t >= 1000; t /= 10) gd++; int gw = gd * 8 + 16;
  nc_rect(bx + 1, by + 1, gw, bh - 2, 0x1d2630);
  nc_clip(bx + 1, by + 1, bx + bw - 1, by + bh - 1);
  int tx = bx + gw + 6, ty = by + 6; int s0 = d->cur < d->anc ? d->cur : d->anc, s1 = d->cur < d->anc ? d->anc : d->cur;
  int p = ed_rowstart(s, d->sy);
  for(int r = 0; r < d->rows + 1 && d->sy + r < nl; r++){
    int ly = ty + r * 16, le = ed_le(s, p); char num[16]; snprintf(num, sizeof num, "%d", d->sy + r + 1);
    nc_clip(bx + 1, by + 1, bx + bw - 1, by + bh - 1); nc_text(bx + gw - 8 - nc_tw(num), ly, num, NC_MUT, 0);
    nc_clip(bx + gw + 1, by + 1, bx + bw - 1, by + bh - 1);
    unsigned char colb[1024]; int ll = le - p; if(syn && ll < 1000) syn_line(s + p, ll, colb); else memset(colb, 0, sizeof colb);
    int c = 0, i = p;
    for(;;){
      int px = tx + (c - d->sx) * 8;
      if(i >= le){ if(s0 != s1 && le >= s0 && le < s1) nc_rect(px, ly, 8, 16, NC_SEL); break; }
      int sel = i >= s0 && i < s1;
      if(s[i] == '\t'){ int c2 = (c / 4 + 1) * 4; if(sel) nc_rect(px, ly, (c2 - c) * 8, 16, NC_SEL); c = c2; i++; continue; }
      if(sel) nc_rect(px, ly, 8, 16, NC_SEL);
      const char *q = s + i; unsigned cp = u8next(&q); int k = (syn && ll < 1000) ? colb[i - p] : 0; uint32_t cc = nw_tokcol(k);
      nc_glyph(px, ly, cp, cc); if(k == 4) nc_glyph(px + 1, ly, cp, cc);
      c++; i = (int)(q - s);
    }
    p = le + (s[le] ? 1 : 0);
  }
  if(focused && ((int)((now() - NS.blink) * 2) & 1) == 0){
    int r = ed_row(s, d->cur) - d->sy, c = ed_col(s, d->cur) - d->sx;
    if(r >= 0 && r < d->rows + 1) nc_rect(tx + c * 8, ty + r * 16, 2, 16, NC_FG);
  }
  nc_clip(0, 0, NW_W, NW_H);
}
static void nw_draw_widget(NWd *d, int ox, int oy, int hot, int focused, int popup){
  int x = ox + d->x, y = oy + d->y; int ty = y + (d->h - 16) / 2; const char *lab = d->text ? d->text : "";
  switch(d->t){
  case UW_LABEL: nc_text(x, y, lab, NC_FG, 0); break;
  case UW_TITLE: nc_text(x, y + 3, lab, NC_FG, 1); break;
  case UW_SEP: nc_rect(x, y, d->w, 1, NC_BD); break;
  case UW_BUTTON: nc_rbox(x, y, d->w, d->h, NC_PNL, hot ? NC_ACC : NC_BD); nc_text(x + 12, y + 6, lab, NC_FG, 0); break;
  case UW_SLIDER: {
    nc_text(x, ty, lab, NC_FG, 0); double v = atof(d->val), r = d->mx > d->mn ? (v - d->mn) / (d->mx - d->mn) : 0; if(r < 0) r = 0; if(r > 1) r = 1;
    int tx = x + d->bx, tw = d->bw - 12; nc_rect(tx + 6, y + 10, tw, 4, NC_BD); nc_rect(tx + 6, y + 10, (int)(tw * r), 4, NC_ACC);
    nc_rbox(tx + (int)(tw * r), y + 4, 12, 16, hot ? NC_FG : NC_MUT, NC_BD); break;
  }
  case UW_CHECK: {
    nc_rbox(x, y + 4, 16, 16, NC_PNL, focused || hot ? NC_ACC : NC_BD);
    if(d->val && d->val[0] == '1'){ nc_rect(x + 4, y + 8, 8, 8, NC_ACC); }
    nc_text(x + 24, ty, lab, NC_FG, 0); break;
  }
  case UW_TEXTBOX: {
    nc_text(x, ty, lab, NC_FG, 0); int bx = x + d->bx; nc_rbox(bx, y, d->bw, d->bh, NC_PNL, focused ? NC_ACC : NC_BD);
    nc_clip(bx + 4, y + 2, bx + d->bw - 4, y + d->bh - 2); const char *s = d->val; int vis = (d->bw - 16) / 8, ccol = ed_chars(s, d->cur); int off = ccol > vis - 1 ? ccol - (vis - 1) : 0;
    int s0 = d->cur < d->anc ? d->cur : d->anc, s1 = d->cur < d->anc ? d->anc : d->cur;
    int px = bx + 8, i = 0, k = 0; while(1){ if(k >= off){ if(i >= s0 && i < s1) nc_rect(px, y + 6, 8, 16, NC_SEL); } if(!s[i]) break; const char *q = s + i; unsigned cp = u8next(&q); if(k >= off){ nc_glyph(px, y + 6, cp, NC_FG); px += 8; } i = (int)(q - s); k++; }
    if(focused && ((int)((now() - NS.blink) * 2) & 1) == 0) nc_rect(bx + 8 + (ccol - off) * 8, y + 6, 2, 16, NC_FG);
    nc_clip(0, 0, NW_W, NW_H); break;
  }
  case UW_DROPDOWN: {
    nc_text(x, ty, lab, NC_FG, 0); int bx = x + d->bx; nc_rbox(bx, y, d->bw, d->bh, NC_PNL, focused || popup || hot ? NC_ACC : NC_BD);
    nc_clip(bx + 4, y + 2, bx + d->bw - 24, y + d->bh - 2); nc_text(bx + 8, y + 6, d->val, NC_FG, 0); nc_clip(0, 0, NW_W, NW_H);
    int ax = bx + d->bw - 18, ay = y + 12; for(int r = 0; r < 4; r++) nc_rect(ax + r, ay + r, 9 - 2 * r, 1, NC_MUT); break;
  }
  case UW_LIST: {
    nc_text(x, y, lab, NC_FG, 0); int bx = x + d->bx; nc_rbox(bx, y, d->bw, d->bh, NC_PNL, focused ? NC_ACC : NC_BD);
    int n = nw_nopts(d->opts), r = d->rows > 1 ? d->rows : 8; char b[128]; nc_clip(bx + 1, y + 1, bx + d->bw - 1, y + d->bh - 1);
    for(int i = 0; i < r && d->sy + i < n; i++){ nw_opt(d->opts, d->sy + i, b, sizeof b); int sel = !strcmp(b, d->val); if(sel) nc_rect(bx + 2, y + 4 + i * 16, d->bw - 4, 16, NC_SEL); nc_text(bx + 8, y + 4 + i * 16, b, NC_FG, 0); }
    nc_clip(0, 0, NW_W, NW_H); break;
  }
  case UW_PROGRESS: {
    nc_text(x, ty, lab, NC_FG, 0); int bx = x + d->bx; nc_rbox(bx, y + 5, d->bw, 14, NC_PNL, NC_BD);
    double v = atof(d->val), r = d->mx > d->mn ? (v - d->mn) / (d->mx - d->mn) : 0; if(r < 0) r = 0; if(r > 1) r = 1; if(r > 0) nc_rect(bx + 2, y + 7, (int)((d->bw - 4) * r), 10, NC_ACC); break;
  }
  case UW_TEXTAREA: {
    if(lab[0]) nc_text(x, y, lab, NC_MUT, 1);
    nw_draw_edit(d, x, y, focused); break;
  }
  }
}
static void nw_stage(int *sx, int *sy, int *sw, int *sh){ int top = NBAR + NS.panel_h; *sx = 0; *sy = top; *sw = NW_W; *sh = NW_H - top; }
static void nw_paint(void){
  nc_clip(0, 0, NW_W, NW_H); nc_rect(0, 0, NW_W, NW_H, NC_BG);
  if(NBAR > 0){ nc_rect(0, 0, NW_W, NBAR, NC_PNL); nc_rect(0, NBAR - 1, NW_W, 1, NC_BD); nc_text(12, 9, "Logl", NC_FG, 1); }
  int bw = nc_tw("START") + 24; if(NBAR > 0) nc_rbox(NW_W - bw - 10, 4, bw, 26, NC_ACC, NC_ACC); if(NBAR > 0) nc_text(NW_W - bw - 10 + 12, 9, "START", 0x101820, 1);
  int fh = NS.fh; (void)fh;
  nw_layout(NW_W); int avail = (NW_H - NBAR) * 72 / 100; NS.panel_h = NS.content_h > avail ? avail : NS.content_h; if(NS.panel_h < 0) NS.panel_h = 0;
  if(NS.scroll > NS.content_h - NS.panel_h) NS.scroll = NS.content_h - NS.panel_h; if(NS.scroll < 0) NS.scroll = 0;
  if(NS.panel_h > 0){
    nc_clip(0, NBAR, NW_W, NBAR + NS.panel_h); int ox = 0, oy = NBAR - NS.scroll;
    for(int i = 0; i < NWN; i++){ NWd *d = &NWL[i]; if(d->y + d->h < NS.scroll - 20 || d->y > NS.scroll + NS.panel_h + 20) continue; nw_draw_widget(d, ox, oy, i == NS.hot, !strcmp(d->id, NS.fid), !strcmp(d->id, NS.pid)); }
    nc_clip(0, 0, NW_W, NW_H); nc_rect(0, NBAR + NS.panel_h - 1, NW_W, 1, NC_BD);
  }
  int sx, sy, sw, sh; nw_stage(&sx, &sy, &sw, &sh);
  NS.sc = 0; NS.dw = NS.dh = 0;
  if(NS.fr && NS.fw > 0 && NS.fh > 0 && sw > 0 && sh > 0){
    double s = (double)sw / NS.fw; if((double)sh / NS.fh < s) s = (double)sh / NS.fh; if(s >= 1) s = floor(s);
    int dw = (int)(NS.fw * s), dh = (int)(NS.fh * s); if(dw < 1) dw = 1; if(dh < 1) dh = 1;
    int ox = sx + (sw - dw) / 2, oy = sy + (sh - dh) / 2; NS.ox = ox; NS.oy = oy; NS.dw = dw; NS.dh = dh; NS.sc = 1;
    nc_clip(sx, sy, sx + sw, sy + sh);
    for(int j = 0; j < dh; j++){
      int yy = oy + j; if(yy < nc_y0 || yy >= nc_y1) continue; const unsigned char *src = NS.fr + (size_t)(j * NS.fh / dh) * NS.fw * 3; uint32_t *dst = NP + (size_t)yy * NW_W;
      for(int i = 0; i < dw; i++){ int xx = ox + i; if(xx < nc_x0 || xx >= nc_x1) continue; const unsigned char *p = src + (size_t)(i * NS.fw / dw) * 3; dst[xx] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
    }
    nc_clip(0, 0, NW_W, NW_H);
  }
  NWd *pw = NS.pid[0] ? nw_byid(NS.pid) : NULL;     /* open dropdown: drawn last, over everything */
  if(pw && pw->t == UW_DROPDOWN){
    int n = nw_nopts(pw->opts), vis = n > 12 ? 12 : n, px = pw->x + pw->bx, py = NBAR - NS.scroll + pw->y + pw->bh; char b[128];
    nc_rbox(px, py, pw->bw, vis * 20 + 8, NC_PNL, NC_ACC);
    for(int i = 0; i < vis; i++){ nw_opt(pw->opts, pw->sy + i, b, sizeof b); int sel = !strcmp(b, pw->val); if(sel) nc_rect(px + 2, py + 4 + i * 20, pw->bw - 4, 20, NC_SEL); nc_text(px + 8, py + 6 + i * 20, b, NC_FG, 0); }
  }
  if(NS.back && NS.back->swcur){ int x = NS.mx, y = NS.my; for(int r = 0; r < 14; r++) nc_rect(x, y + r, r / 2 + 1 > 8 ? 8 : r / 2 + 1, 1, 0xffffff); nc_rect(x, y, 1, 14, 0x000000); }
}

/* ---- input ---- */
static int nw_panel_at(int x, int y, int *idx){   /* widget under (x,y) window coords, if the point is in the panel */
  *idx = -1; if(NS.panel_h <= 0 || y < NBAR || y >= NBAR + NS.panel_h) return 0;
  int py = y - NBAR + NS.scroll;
  for(int i = NWN - 1; i >= 0; i--){ NWd *d = &NWL[i]; if(d->t == UW_LABEL || d->t == UW_TITLE || d->t == UW_SEP || d->t == UW_BREAK) continue;
    if(x >= d->x + d->bx && x < d->x + d->bx + d->bw && py >= d->y + d->by && py < d->y + d->by + d->bh && d->bw > 0){ *idx = i; return 1; } }
  return 1;
}
static int nw_in_canvas(int x, int y, int *fx, int *fy){
  if(!NS.sc || NS.dw <= 0) return 0; int cx = x - NS.ox, cy = y - NS.oy; *fx = cx * NS.fw / NS.dw; *fy = cy * NS.fh / NS.dh;
  return cx >= 0 && cy >= 0 && cx < NS.dw && cy < NS.dh;
}
static int nw_fdiv(int a, int b){ return a >= 0 ? a / b : -((-a + b - 1) / b); }
static void nw_canvas_ev(const char *sub, int x, int y, int b){
  int dw = NS.dw ? NS.dw : 1, dh = NS.dh ? NS.dh : 1; char m[100];
  snprintf(m, sizeof m, "c,%s,%d,%d,%d", sub, nw_fdiv((x - NS.ox) * NS.fw, dw), nw_fdiv((y - NS.oy) * NS.fh, dh), b); nw_post(m);
}
static void nw_set_focus(NWd *d){ NWd *old = NS.fid[0] ? nw_byid(NS.fid) : NULL; if(old && old != d) nw_flush(old); NS.fid[0] = 0; if(d) snprintf(NS.fid, sizeof NS.fid, "%s", d->id); NS.blink = now(); }
static void nw_text_click(NWd *d, int x, int y, int drag){
  int wx = x, wy = y - NBAR + NS.scroll; const char *s = d->val; int p;
  if(d->t == UW_TEXTBOX){ int vis = (d->bw - 16) / 8, off = ed_chars(s, d->cur) > vis - 1 ? ed_chars(s, d->cur) - (vis - 1) : 0, col = (wx - (d->x + d->bx + 8) + 4) / 8 + off; if(col < 0) col = 0; p = 0; for(int k = 0; k < col && s[p]; k++) p = ed_next(s, p); }
  else { int nl = ed_rows(s), gd = 3; for(int t = nl; t >= 1000; t /= 10) gd++; int tx = d->x + d->bx + gd * 8 + 16 + 6; int r = d->sy + (wy - (d->y + d->by + 6)) / 16; if(wy - (d->y + d->by + 6) < 0) r = d->sy - 1; if(r < 0) r = 0; if(r >= nl) r = nl - 1; int col = (wx - tx + 4) / 8 + d->sx; if(col < 0) col = 0; p = ed_atcol(s, ed_rowstart(s, r), col); }
  d->cur = p; if(!drag) d->anc = p; d->want = -1; nw_see(d); NS.blink = now(); nw_report_cursor(d);
}
static void nw_set_value(NWd *d, const char *v){ free(d->val); d->val = xs(v); pthread_mutex_lock(&WM); UW *w = ui_find(d->id); if(w){ free(w->val); w->val = xs(v); } pthread_mutex_unlock(&WM); nw_post_ui("input", d->id, v); }
static void nw_slider_to(NWd *d, int x){ int tw = d->bw - 12; double r = (double)(x - (d->x + d->bx + 6)) / (tw > 0 ? tw : 1); if(r < 0) r = 0; if(r > 1) r = 1; double v = floor(d->mn + r * (d->mx - d->mn) + 0.5); char b[40]; snprintf(b, sizeof b, "%.0f", v); if(strcmp(b, d->val)) nw_set_value(d, b); }
static void nw_mouse(const NEv *e){
  int x = e->x, y = e->y, idx = -1; NS.mx = x; NS.my = y;
  if(e->t == NE_MOVE){
    NS.btns = e->b;
    if(NS.cap == 1){ nw_canvas_ev("move", x, y, e->b); return; }
    if(NS.cap == 2){ NWd *d = nw_byid(NS.fid); if(d) nw_slider_to(d, x); return; }
    if(NS.cap == 3){ NWd *d = nw_byid(NS.fid); if(d) nw_text_click(d, x, y, 1); return; }
    int old = NS.hot; nw_panel_at(x, y, &idx); NS.hot = idx; (void)old;
    int fx, fy; if(nw_in_canvas(x, y, &fx, &fy)) nw_canvas_ev("move", x, y, e->b);
    return;
  }
  if(e->t == NE_UP){ if(NS.cap == 1) nw_canvas_ev("up", x, y, e->b); NS.cap = 0; return; }
  if(e->t == NE_WHEEL){
    int in = nw_panel_at(x, y, &idx);
    if(in && idx >= 0 && (NWL[idx].t == UW_TEXTAREA || NWL[idx].t == UW_LIST)){ NWd *d = &NWL[idx]; int tot = d->t == UW_TEXTAREA ? ed_rows(d->val) : nw_nopts(d->opts); d->sy += e->b * 3; if(d->sy > tot - 1) d->sy = tot - 1; if(d->sy < 0) d->sy = 0; }
    else if(in) NS.scroll += e->b * 40; return;
  }
  if(e->t != NE_DOWN) return;
  if(e->b != 0) { int fx, fy; if(nw_in_canvas(x, y, &fx, &fy)){ nw_canvas_ev("down", x, y, e->b); NS.cap = 1; } return; }
  /* popup of an open dropdown takes the click first */
  if(NS.pid[0]){
    NWd *pw = nw_byid(NS.pid); int px = pw ? pw->x + pw->bx : 0, py = pw ? NBAR - NS.scroll + pw->y + pw->bh : 0;
    if(pw){ int n = nw_nopts(pw->opts), vis = n > 12 ? 12 : n; if(x >= px && x < px + pw->bw && y >= py && y < py + vis * 20 + 8){ int i = (y - py - 4) / 20; if(i >= 0 && i < vis){ char b[128]; nw_opt(pw->opts, pw->sy + i, b, sizeof b); nw_set_value(pw, b); } } }
    NS.pid[0] = 0; return;
  }
  int bw = nc_tw("START") + 24;
  if(y < NBAR){ if(x >= NW_W - bw - 10 && x < NW_W - 10 && y >= 4 && y < 30) nw_post("s,press"); nw_set_focus(NULL); return; }
  if(nw_panel_at(x, y, &idx)){
    if(idx < 0){ nw_set_focus(NULL); return; }
    NWd *d = &NWL[idx];
    switch(d->t){
    case UW_BUTTON: nw_set_focus(NULL); { char b[200]; snprintf(b, sizeof b, "u,press,%s,", d->id); nw_post(b); } break;
    case UW_SLIDER: nw_set_focus(d); NS.cap = 2; nw_slider_to(d, x); break;
    case UW_CHECK: nw_set_focus(d); nw_set_value(d, d->val && d->val[0] == '1' ? "0" : "1"); break;
    case UW_TEXTBOX: case UW_TEXTAREA: nw_set_focus(d); nw_text_click(d, x, y, 0); NS.cap = 3; break;
    case UW_DROPDOWN: nw_set_focus(d); snprintf(NS.pid, sizeof NS.pid, "%s", d->id); { int n = nw_nopts(d->opts); (void)n; } break;
    case UW_LIST: { nw_set_focus(d); int i = d->sy + (y - NBAR + NS.scroll - d->y - 4) / 16; if(i >= 0 && i < nw_nopts(d->opts)){ char b[128]; nw_opt(d->opts, i, b, sizeof b); if(strcmp(b, d->val)) nw_set_value(d, b); } break; }
    default: nw_set_focus(NULL); break;
    }
    return;
  }
  int fx, fy; nw_set_focus(NULL);
  if(nw_in_canvas(x, y, &fx, &fy)){ nw_canvas_ev("down", x, y, e->b); NS.cap = 1; }
}
static void nw_key(const NEv *e){
  NWd *f = NS.fid[0] ? nw_byid(NS.fid) : NULL;
  if(NS.pid[0]){ if(e->b && !strcmp(e->key, "Escape")) NS.pid[0] = 0; return; }
  if(nw_textual(f)){
    if(!e->b) return;
    if(f->t == UW_TEXTBOX && !strcmp(e->key, "Tab")){ int i = (int)(f - NWL); for(int k = 1; k <= NWN; k++){ NWd *n = &NWL[(i + k) % NWN]; if(nw_textual(n)){ nw_set_focus(n); break; } } return; }
    if(!strcmp(e->key, "Escape")){ nw_set_focus(NULL); return; }
    ed_key(f, e); return;
  }
  nw_post_key(e->b ? "down" : "up", e->key);
}
static void nw_event(const NEv *e){
  switch(e->t){
  case NE_KEY: nw_key(e); break;
  case NE_CHAR: { NWd *f = NS.fid[0] ? nw_byid(NS.fid) : NULL; if(nw_textual(f)) ed_char(f, e->txt); } break;
  case NE_MOVE: case NE_DOWN: case NE_UP: case NE_WHEEL: nw_mouse(e); break;
  case NE_RESIZE: if(e->x > 0 && e->y > 0 && (e->x != NW_W || e->y != NW_H)){ NW_W = e->x; NW_H = e->y; NP = xr(NP, (size_t)NW_W * NW_H * sizeof(uint32_t)); } break;
  case NE_CLOSE: S.win.closed = 1; S.stop = 1; break;
  default: break;
  }
}
static void nw_beep_queue(void){
  char snd[256]; pthread_mutex_lock(&WM); snprintf(snd, sizeof snd, "%s", S.win.snd); S.win.snd[0] = 0; pthread_mutex_unlock(&WM);
  if(!snd[0] || !NS.back || !NS.back->beep) return;
  for(char *p = snd, *e; p && *p; p = e ? e + 1 : NULL){ e = strchr(p, ';'); if(e) *e = 0; double f = 0, ms = 0; if(sscanf(p, "%lf,%lf", &f, &ms) == 2 && f > 0 && ms > 0) NS.back->beep(f, ms); }
}
static void *nw_main(void *a){
  (void)a; NBack *B = NS.back; NEv e; double lastpaint = 0; int need = 1, pmove = 0; unsigned lfv = 0;
  while(!S.win.closed){
    int got = B->poll(&e, 12);
    while(got){ nw_event(&e); if(e.t == NE_MOVE && B->fastcur) pmove = 1; else need = 1; got = B->poll(&e, 0); }
    if(pmove && now() - lastpaint > 0.07){ need = 1; }
    if(need) pmove = 0;
    if(nw_sync()) need = 1;
    pthread_mutex_lock(&WM);
    if(S.win.fver != lfv && S.win.fd){ size_t n = (size_t)S.win.fw * S.win.fh * 3; if(NS.fw != S.win.fw || NS.fh != S.win.fh) NS.fr = xr(NS.fr, n); memcpy(NS.fr, S.win.fd, n); NS.fw = S.win.fw; NS.fh = S.win.fh; lfv = S.win.fver; need = 1; }
    pthread_mutex_unlock(&WM);
    { NWd *f = NS.fid[0] ? nw_byid(NS.fid) : NULL; if(f){ if(f->chg && f->dirty && now() - f->dirty > 0.25) nw_flush(f); if(nw_textual(f) && now() - lastpaint > 0.25) need = 1; } }
    nw_beep_queue();
    if(need && now() - lastpaint > 0.008){ nw_paint(); B->blit(NP, NW_W, NW_H); lastpaint = now(); need = 0; }
  }
  if(B->close) B->close();
  return NULL;
}

#ifndef _WIN32
/* ---- backend: X11, speaking the protocol directly over the socket (no libX11 needed, so it also works in a static binary) ---- */
#include <sys/un.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   /* macOS: SIGPIPE is ignored by main() instead */
#endif
#include <poll.h>
static struct {
  int fd; unsigned id, root, win, gc, depth; int bpp, msb, w, h, maxreq, kmin, kmax, kpk; unsigned *ks; unsigned del_atom;
  unsigned char la[32]; int hasla; NEv oq[6]; int nq, qh;
} XB;
static unsigned x_u16(const unsigned char *p){ return p[0] | (p[1] << 8); }
static unsigned x_u32(const unsigned char *p){ return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }
static void x_p16(unsigned char *p, unsigned v){ p[0] = v & 255; p[1] = (v >> 8) & 255; }
static void x_p32(unsigned char *p, unsigned v){ p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = (v >> 24) & 255; }
static int x_wr(const void *d, size_t n){ const char *p = d; while(n){ ssize_t k = send(XB.fd, p, n, MSG_NOSIGNAL); if(k <= 0) return -1; p += k; n -= (size_t)k; } return 0; }
static int x_rd(void *d, size_t n){ char *p = d; while(n){ ssize_t k = recv(XB.fd, p, n, 0); if(k <= 0) return -1; p += k; n -= (size_t)k; } return 0; }
static int x_connect(const char *disp, int *dn){
  const char *c = strrchr(disp, ':'); if(!c) return -1; int n = atoi(c + 1); *dn = n;
  if(c == disp || !strncmp(disp, "unix", 4)){
    int s = socket(AF_UNIX, SOCK_STREAM, 0); struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX; snprintf(a.sun_path, sizeof a.sun_path, "/tmp/.X11-unix/X%d", n);
    if(s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a) == 0) return s; if(s >= 0) close(s); return -1;
  }
  char host[200]; snprintf(host, sizeof host, "%.*s", (int)(c - disp), disp); char port[16]; snprintf(port, sizeof port, "%d", 6000 + n);
  struct addrinfo hi, *r = NULL; memset(&hi, 0, sizeof hi); hi.ai_socktype = SOCK_STREAM; if(getaddrinfo(host, port, &hi, &r) || !r) return -1;
  int s = socket(r->ai_family, SOCK_STREAM, 0); if(s >= 0 && connect(s, r->ai_addr, r->ai_addrlen)){ close(s); s = -1; } freeaddrinfo(r); return s;
}
/* MIT-MAGIC-COOKIE-1 from ~/.Xauthority (or $XAUTHORITY) for this display */
static int x_cookie(int dn, unsigned char *out){
  const char *f = getenv("XAUTHORITY"); char pth[400]; if(!f){ const char *h = getenv("HOME"); if(!h) return 0; snprintf(pth, sizeof pth, "%s/.Xauthority", h); f = pth; }
  FILE *fp = fopen(f, "rb"); if(!fp) return 0; char host[200] = ""; gethostname(host, sizeof host - 1); char num[16]; snprintf(num, sizeof num, "%d", dn); int found = 0;
  for(int pass = 0; pass < 2 && !found; pass++){
    rewind(fp);
    for(;;){
      unsigned char h2[2]; if(fread(h2, 1, 2, fp) != 2) break; unsigned fam = (h2[0] << 8) | h2[1]; char *f4[4] = {0}; int ln[4] = {0}, bad = 0;
      for(int i = 0; i < 4; i++){ if(fread(h2, 1, 2, fp) != 2){ bad = 1; break; } ln[i] = (h2[0] << 8) | h2[1]; f4[i] = xm((size_t)ln[i] + 1); if(ln[i] && fread(f4[i], 1, (size_t)ln[i], fp) != (size_t)ln[i]){ bad = 1; break; } f4[i][ln[i]] = 0; }
      if(!bad && !strcmp(f4[2], "MIT-MAGIC-COOKIE-1") && ln[3] == 16 && (!f4[1][0] || !strcmp(f4[1], num)) && (pass == 1 || fam == 65535 || (fam == 256 && !strcmp(f4[0], host)))){ memcpy(out, f4[3], 16); found = 1; }
      for(int i = 0; i < 4; i++) free(f4[i]);
      if(bad || found) break;
    }
  }
  fclose(fp); return found;
}
static void x_req(unsigned char *b, int op, int data, int words){ b[0] = (unsigned char)op; b[1] = (unsigned char)data; x_p16(b + 2, (unsigned)words); }
static unsigned x_atom(const char *name){
  unsigned char b[64]; int n = (int)strlen(name); int words = 2 + (n + 3) / 4; unsigned char *q = xm((size_t)words * 4); memset(q, 0, (size_t)words * 4);
  x_req(q, 16, 0, words); x_p16(q + 4, (unsigned)n); memcpy(q + 8, name, (size_t)n); int r = x_wr(q, (size_t)words * 4); free(q); if(r) return 0;
  for(;;){ if(x_rd(b, 32)) return 0; if(b[0] == 1) return x_u32(b + 8); if(b[0] == 0) return 0; }
}
static int x_open(int *w, int *h, const char *title){
  const char *disp = getenv("DISPLAY"); if(!disp || !*disp) return 0; int dn = 0; XB.fd = x_connect(disp, &dn); if(XB.fd < 0) return 0;
  unsigned char ck[16]; int hasck = x_cookie(dn, ck); const char *an = "MIT-MAGIC-COOKIE-1"; int al = hasck ? (int)strlen(an) : 0, dl = hasck ? 16 : 0;
  unsigned char st[12 + 24 + 16 + 8]; memset(st, 0, sizeof st); st[0] = 'l'; x_p16(st + 2, 11); x_p16(st + 4, 0); x_p16(st + 6, (unsigned)al); x_p16(st + 8, (unsigned)dl);
  int sl = 12 + ((al + 3) & ~3) + ((dl + 3) & ~3); if(al) memcpy(st + 12, an, (size_t)al); if(dl) memcpy(st + 12 + ((al + 3) & ~3), ck, 16);
  if(x_wr(st, (size_t)sl)) goto fail;
  unsigned char hd[8]; if(x_rd(hd, 8) || hd[0] != 1) goto fail; size_t n = (size_t)x_u16(hd + 6) * 4; unsigned char *su = xm(n + 1); if(x_rd(su, n)){ free(su); goto fail; }
  XB.id = x_u32(su + 4); unsigned mask = x_u32(su + 8); int vl = (int)x_u16(su + 16); XB.maxreq = (int)x_u16(su + 18); int nroots = su[20], nfmt = su[21]; XB.msb = su[22] != 0; XB.kmin = su[26]; XB.kmax = su[27];
  (void)nroots; size_t o = 32 + (size_t)((vl + 3) & ~3); unsigned char *fm = su + o; o += (size_t)nfmt * 8; unsigned char *sc = su + o;
  XB.root = x_u32(sc); XB.depth = sc[38]; unsigned rvis = x_u32(sc + 32); (void)rvis; XB.bpp = 0; for(int i = 0; i < nfmt; i++) if(fm[i * 8] == XB.depth) XB.bpp = fm[i * 8 + 1];
  int sw = (int)x_u16(sc + 20), sh = (int)x_u16(sc + 22); free(su); (void)sw; (void)sh;
  if(XB.bpp != 32 || (XB.depth != 24 && XB.depth != 32)) goto fail;
  XB.win = XB.id | (mask & (0 - mask)); XB.gc = XB.id | ((mask & (0 - mask)) * 2); if(!(XB.gc & mask)) goto fail;
  XB.w = *w; XB.h = *h;
  unsigned char cw[40]; memset(cw, 0, sizeof cw); x_req(cw, 1, 0, 10); x_p32(cw + 4, XB.win); x_p32(cw + 8, XB.root); x_p16(cw + 16, (unsigned)*w); x_p16(cw + 18, (unsigned)*h);
  x_p16(cw + 22, 1); x_p32(cw + 24, 0); x_p32(cw + 28, 0x2 | 0x800); x_p32(cw + 32, 0x101820); x_p32(cw + 36, 1 | 2 | 4 | 8 | 0x40 | 0x8000 | 0x20000);
  if(x_wr(cw, 40)) goto fail;
  unsigned char gc[16]; memset(gc, 0, sizeof gc); x_req(gc, 55, 0, 4); x_p32(gc + 4, XB.gc); x_p32(gc + 8, XB.win); if(x_wr(gc, 16)) goto fail;
  { int tl = (int)strlen(title); int words = 6 + (tl + 3) / 4; unsigned char *q = xm((size_t)words * 4); memset(q, 0, (size_t)words * 4); x_req(q, 18, 0, words); x_p32(q + 4, XB.win); x_p32(q + 8, 39); x_p32(q + 12, 31); q[16] = 8; x_p32(q + 20, (unsigned)tl); memcpy(q + 24, title, (size_t)tl); x_wr(q, (size_t)words * 4); free(q); }
  { unsigned wp = x_atom("WM_PROTOCOLS"); XB.del_atom = x_atom("WM_DELETE_WINDOW");
    if(wp && XB.del_atom){ unsigned char q[24]; memset(q, 0, sizeof q); x_req(q, 18, 0, 6); x_p32(q + 4, XB.win); x_p32(q + 8, wp); x_p32(q + 12, 4); q[16] = 32; x_p32(q + 20, 1); unsigned char q2[28]; memcpy(q2, q, 20); x_req(q2, 18, 0, 7); x_p32(q2 + 20, 1); x_p32(q2 + 24, XB.del_atom); x_wr(q2, 28); } }
  { unsigned char mp[8]; x_req(mp, 8, 0, 2); x_p32(mp + 4, XB.win); x_wr(mp, 8); }
  { int cnt = XB.kmax - XB.kmin + 1; unsigned char q[8]; x_req(q, 101, 0, 2); q[4] = (unsigned char)XB.kmin; q[5] = (unsigned char)cnt; q[6] = q[7] = 0; x_wr(q, 8);
    unsigned char r[32]; for(;;){ if(x_rd(r, 32)) goto fail; if(r[0] == 1) break; if(r[0] == 0) continue; }
    XB.kpk = r[1]; size_t ln = (size_t)x_u32(r + 4) * 4; unsigned char *d = xm(ln + 1); if(ln && x_rd(d, ln)){ free(d); goto fail; }
    XB.ks = xm(ln + 4); for(size_t i = 0; i < ln / 4; i++) XB.ks[i] = x_u32(d + i * 4); free(d); }
  return 1;
fail: if(XB.fd >= 0) close(XB.fd); XB.fd = -1; return 0;
}
static const struct { unsigned ks; const char *nm; } XKN[] = {
  {0xff08, "Backspace"}, {0xff09, "Tab"}, {0xfe20, "Tab"}, {0xff0d, "Enter"}, {0xff8d, "Enter"}, {0xff1b, "Escape"}, {0xff50, "Home"}, {0xff51, "ArrowLeft"}, {0xff52, "ArrowUp"}, {0xff53, "ArrowRight"}, {0xff54, "ArrowDown"},
  {0xff55, "PageUp"}, {0xff56, "PageDown"}, {0xff57, "End"}, {0xffff, "Delete"}, {0xff63, "Insert"}, {0xffe1, "Shift"}, {0xffe2, "Shift"}, {0xffe3, "Control"}, {0xffe4, "Control"}, {0xffe9, "Alt"}, {0xffea, "Alt"},
  {0xfe03, "AltGraph"}, {0xffe7, "Meta"}, {0xffe8, "Meta"}, {0xffeb, "Meta"}, {0xffec, "Meta"}, {0xffe5, "CapsLock"}, {0xff7f, "NumLock"}, {0xff14, "ScrollLock"}, {0xff13, "Pause"}, {0xff67, "ContextMenu"},
  {0xffaa, "*"}, {0xffab, "+"}, {0xffad, "-"}, {0xffae, "."}, {0xffaf, "/"}, {0, NULL}
};
static int x_utf8(unsigned cp, char *o){ if(cp < 0x80){ o[0] = (char)cp; return 1; } if(cp < 0x800){ o[0] = (char)(0xc0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 63)); return 2; } o[0] = (char)(0xe0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63)); return 3; }
static unsigned x_dead = 0;   /* pending dead key (acute, grave, circumflex, tilde, diaeresis) */
static unsigned x_compose(unsigned dead, unsigned ch){
  static const struct { unsigned d; const char *base, *res; } T[] = {   /* res = UTF-32 list encoded as latin-1 chars */
    {0xfe51, "aeiouAEIOUy", "\xe1\xe9\xed\xf3\xfa\xc1\xc9\xcd\xd3\xda\xfd"}, {0xfe50, "aeiouAEIOU", "\xe0\xe8\xec\xf2\xf9\xc0\xc8\xcc\xd2\xd9"},
    {0xfe52, "aeiouAEIOU", "\xe2\xea\xee\xf4\xfb\xc2\xca\xce\xd4\xdb"}, {0xfe53, "anoANO", "\xe3\xf1\xf5\xc3\xd1\xd5"}, {0xfe57, "aeiouyAEIOU", "\xe4\xeb\xef\xf6\xfc\xff\xc4\xcb\xcf\xd6\xdc"}, {0, NULL, NULL} };
  for(int i = 0; T[i].d; i++) if(T[i].d == dead){ const char *p = strchr(T[i].base, (int)ch); if(p && ch) return (unsigned char)T[i].res[p - T[i].base]; }
  if(dead == 0xfe51) return 0xb4; if(dead == 0xfe50) return '`'; if(dead == 0xfe52) return '^'; if(dead == 0xfe53) return '~'; if(dead == 0xfe57) return 0xa8; return ch;
}
static void x_push(const NEv *e){ if(XB.nq < 6) XB.oq[XB.nq++] = *e; }
static void x_key(const unsigned char *ev, int down){
  unsigned kc = ev[1], st = x_u16(ev + 28); if(kc < (unsigned)XB.kmin || kc > (unsigned)XB.kmax || !XB.kpk) return;
  const unsigned *k = XB.ks + (size_t)(kc - (unsigned)XB.kmin) * (size_t)XB.kpk; int shift = (st & 1) != 0, lock = (st & 2) != 0, altgr = (st & 0x80) != 0;
  unsigned ks = k[0]; if(altgr && XB.kpk > 4 && k[4]) ks = (shift && XB.kpk > 5 && k[5]) ? k[5] : k[4]; else if(shift && XB.kpk > 1 && k[1]) ks = k[1];
  if(lock && !altgr && ((ks >= 'a' && ks <= 'z') || (ks >= 'A' && ks <= 'Z') || (ks >= 0xe0 && ks <= 0xfe && ks != 0xf7))){ if(!shift){ if(ks >= 'a' && ks <= 'z') ks -= 32; else if(ks >= 0xe0) ks -= 32; } else { if(ks >= 'A' && ks <= 'Z') ks += 32; } }
  if(ks >= 0xffb0 && ks <= 0xffb9) ks = (st & 0x10) ? '0' + (ks - 0xffb0) : (ks == 0xffb4 ? 0xff51 : ks == 0xffb6 ? 0xff53 : ks == 0xffb8 ? 0xff52 : ks == 0xffb2 ? 0xff54 : 0);
  NEv e; memset(&e, 0, sizeof e); e.t = NE_KEY; e.b = down; e.mods = (shift ? NM_SHIFT : 0) | ((st & 4) ? NM_CTRL : 0) | ((st & 8) ? NM_ALT : 0);
  if(ks == 0) return;
  if(down && ks >= 0xfe50 && ks <= 0xfe5f){ x_dead = ks; return; }
  if(ks >= 0xffbe && ks <= 0xffc9){ snprintf(e.key, sizeof e.key, "F%u", ks - 0xffbe + 1); x_push(&e); return; }
  const char *nm = NULL; for(int i = 0; XKN[i].nm; i++) if(XKN[i].ks == ks){ nm = XKN[i].nm; break; }
  if(nm){ snprintf(e.key, sizeof e.key, "%s", nm); x_push(&e); if(down && (ks == 0xffaa || ks == 0xffab || ks == 0xffad || ks == 0xffae || ks == 0xffaf)){ NEv c = e; c.t = NE_CHAR; c.txt[0] = nm[0]; c.txt[1] = 0; x_push(&c); } return; }
  unsigned cp = (ks >= 0x20 && ks <= 0x7e) || (ks >= 0xa0 && ks <= 0xff) ? ks : (ks >= 0x1000100 ? ks - 0x1000000 : 0); if(!cp) return;
  if(down && x_dead){ cp = x_compose(x_dead, cp); x_dead = 0; }
  x_utf8(cp, e.key); e.key[x_utf8(cp, e.key)] = 0; x_push(&e);
  if(down && !(st & (4 | 8))){ NEv c = e; c.t = NE_CHAR; c.b = 0; strcpy(c.txt, e.key); x_push(&c); }
}
static int x_next(unsigned char *ev, int ms){
  if(XB.hasla){ memcpy(ev, XB.la, 32); XB.hasla = 0; return 1; }
  struct pollfd p = { XB.fd, POLLIN, 0 }; if(poll(&p, 1, ms) <= 0) return 0; if(x_rd(ev, 32)){ ev[0] = 33; ev[1] = 0xff; return 1; } return 1;
}
static int x_poll(NEv *e, int ms){
  for(;;){
    if(XB.qh < XB.nq){ *e = XB.oq[XB.qh++]; if(XB.qh == XB.nq) XB.qh = XB.nq = 0; return 1; }
    unsigned char ev[32]; if(!x_next(ev, ms)) return 0; ms = 0; int t = ev[0] & 0x7f; NEv n; memset(&n, 0, sizeof n);
    if(t == 2) x_key(ev, 1);
    else if(t == 3){
      struct pollfd p = { XB.fd, POLLIN, 0 }; int rep = 0;                       /* auto-repeat arrives as Release+Press with the same time: not a real release */
      if(!XB.hasla && poll(&p, 1, 0) > 0){ if(x_rd(XB.la, 32) == 0) XB.hasla = 1; }
      if(XB.hasla && (XB.la[0] & 0x7f) == 2 && XB.la[1] == ev[1] && x_u32(XB.la + 4) == x_u32(ev + 4)) rep = 1;
      if(!rep) x_key(ev, 0);
    }
    else if(t == 4 || t == 5){ int b = ev[1]; n.x = (short)x_u16(ev + 24); n.y = (short)x_u16(ev + 26);
      if(b >= 4 && b <= 5){ if(t == 4){ n.t = NE_WHEEL; n.b = b == 5 ? 1 : -1; x_push(&n); } }
      else if(b >= 1 && b <= 3){ n.t = t == 4 ? NE_DOWN : NE_UP; n.b = b == 1 ? 0 : b == 2 ? 1 : 2; x_push(&n); } }
    else if(t == 6){ unsigned st = x_u16(ev + 28); n.t = NE_MOVE; n.x = (short)x_u16(ev + 24); n.y = (short)x_u16(ev + 26); n.b = ((st >> 8) & 1) | ((st >> 9) & 1 ? 4 : 0) | ((st >> 10) & 1 ? 2 : 0); x_push(&n); }
    else if(t == 12){ n.t = NE_EXPOSE; x_push(&n); }
    else if(t == 22){ int w = (int)x_u16(ev + 20), h = (int)x_u16(ev + 22); if(w != XB.w || h != XB.h){ XB.w = w; XB.h = h; n.t = NE_RESIZE; n.x = w; n.y = h; x_push(&n); } }
    else if(t == 33){ if((ev[1] == 0xff) || (x_u32(ev + 12) == XB.del_atom && XB.del_atom)){ n.t = NE_CLOSE; x_push(&n); } }
    else if(t == 34){ /* keyboard mapping changed: ignored */ }
  }
}
static void x_blit(const uint32_t *px, int w, int h){
  int rowb = w * 4; int maxb = XB.maxreq * 4 - 32; if(maxb < rowb) return; int rows = maxb / rowb; if(rows < 1) rows = 1; if(rows > h) rows = h;
  unsigned char *b = xm((size_t)rows * (size_t)rowb + 24);
  for(int y0 = 0; y0 < h; y0 += rows){
    int n = h - y0 < rows ? h - y0 : rows; size_t dl = (size_t)n * (size_t)rowb; x_req(b, 72, 2, 6 + (int)(dl / 4)); x_p32(b + 4, XB.win); x_p32(b + 8, XB.gc);
    x_p16(b + 12, (unsigned)w); x_p16(b + 14, (unsigned)n); x_p16(b + 16, 0); x_p16(b + 18, (unsigned)y0); b[20] = 0; b[21] = (unsigned char)XB.depth; b[22] = b[23] = 0;
    unsigned char *d = b + 24; const uint32_t *s = px + (size_t)y0 * w;
    for(size_t i = 0; i < (size_t)n * (size_t)w; i++){ uint32_t v = s[i]; if(XB.msb){ d[0] = 0; d[1] = (unsigned char)(v >> 16); d[2] = (unsigned char)(v >> 8); d[3] = (unsigned char)v; } else { d[0] = (unsigned char)v; d[1] = (unsigned char)(v >> 8); d[2] = (unsigned char)(v >> 16); d[3] = 0; } d += 4; }
    if(x_wr(b, 24 + dl)) break;
  }
  free(b);
}
static void x_close(void){ if(XB.fd >= 0){ close(XB.fd); XB.fd = -1; } }
static NBack NB_X11 = { "x11", x_open, x_poll, x_blit, NULL, x_close, 0 };
#endif

/* ---- backend: test (headless, scripted). LOGL_NW_SCRIPT = file or inline commands separated by ';' or newlines:
 *   wait MS | move X Y | down [B] | up [B] | click X Y [B] | wheel N | key [ctrl+|shift+|alt+]NAME | type TEXT | size W H | shot FILE.png | close   (B: 0 left, 1 middle, 2 right) */
static struct { char *sc; size_t pos; double until; int shot; char shotf[300]; unsigned blits, shotb; uint32_t *last; int w, h, mx, my; NEv q[64]; int qh, qn; } NT;
static void nt_push(const NEv *e){ if(NT.qn < 64) NT.q[NT.qn++] = *e; }
static void nt_mouse(int t, int x, int y, int b){ NEv e; memset(&e, 0, sizeof e); e.t = t; e.x = x; e.y = y; e.b = b; nt_push(&e); }
static void nt_key(const char *spec, int down, int up){
  int m = 0; for(;;){ if(!strncasecmp(spec, "ctrl+", 5)){ m |= NM_CTRL; spec += 5; } else if(!strncasecmp(spec, "shift+", 6)){ m |= NM_SHIFT; spec += 6; } else if(!strncasecmp(spec, "alt+", 4)){ m |= NM_ALT; spec += 4; } else break; }
  NEv e; memset(&e, 0, sizeof e); e.t = NE_KEY; e.mods = m; snprintf(e.key, sizeof e.key, "%s", spec);
  if(down){ e.b = 1; nt_push(&e); if(!m && (unsigned char)spec[0] >= 32 && strlen(spec) < 5 && (strlen(spec) == 1 || (unsigned char)spec[0] >= 0x80)){ NEv c = e; c.t = NE_CHAR; c.b = 0; snprintf(c.txt, sizeof c.txt, "%s", spec); nt_push(&c); } }
  if(up){ e.b = 0; nt_push(&e); }
}
static int nt_open(int *w, int *h, const char *title){
  (void)title; const char *s = getenv("LOGL_NW_SCRIPT"); if(!s) return 0;
  FILE *f = fopen(s, "rb"); if(f){ Buf b = {0}; char t[4096]; size_t n; while((n = fread(t, 1, sizeof t, f)) > 0){ for(size_t i = 0; i < n; i++){ char c[2] = {t[i], 0}; bs(&b, c); } } fclose(f); NT.sc = b.s ? b.s : xsn("", 0); } else NT.sc = xsn(s, strlen(s));
  const char *z = getenv("LOGL_NW_SIZE"); int a, b2; if(z && sscanf(z, "%dx%d", &a, &b2) == 2 && a > 0 && b2 > 0){ *w = a; *h = b2; }
  return 1;
}
static int nt_cmd(void){   /* runs the next script command; 0 at the end */
  char *p = NT.sc; while(p[NT.pos] == ';' || p[NT.pos] == '\n' || p[NT.pos] == '\r' || p[NT.pos] == ' ') NT.pos++;
  if(!p[NT.pos]) return 0; size_t e = NT.pos; while(p[e] && p[e] != ';' && p[e] != '\n') e++;
  char ln[400]; size_t n = e - NT.pos; if(n >= sizeof ln) n = sizeof ln - 1; memcpy(ln, p + NT.pos, n); ln[n] = 0; NT.pos = e; while(n && (ln[n - 1] == '\r' || ln[n - 1] == ' ')) ln[--n] = 0;
  char cmd[24] = ""; int off = 0; sscanf(ln, "%23s%n", cmd, &off); const char *arg = ln + off; while(*arg == ' ') arg++;
  int a = 0, b = 0, c = 0; double d = 0;
  if(!strcmp(cmd, "wait")){ d = atof(arg); NT.until = now() + d / 1000.0; }
  else if(!strcmp(cmd, "move")){ if(sscanf(arg, "%d %d", &a, &b) == 2){ NT.mx = a; NT.my = b; nt_mouse(NE_MOVE, a, b, 0); } }
  else if(!strcmp(cmd, "down")){ sscanf(arg, "%d", &c); nt_mouse(NE_DOWN, NT.mx, NT.my, c); }
  else if(!strcmp(cmd, "up")){ sscanf(arg, "%d", &c); nt_mouse(NE_UP, NT.mx, NT.my, c); }
  else if(!strcmp(cmd, "click")){ if(sscanf(arg, "%d %d %d", &a, &b, &c) >= 2){ NT.mx = a; NT.my = b; nt_mouse(NE_MOVE, a, b, 0); nt_mouse(NE_DOWN, a, b, c); nt_mouse(NE_UP, a, b, c); } }
  else if(!strcmp(cmd, "wheel")){ nt_mouse(NE_WHEEL, NT.mx, NT.my, atoi(arg) < 0 ? -1 : 1); }
  else if(!strcmp(cmd, "key")){ nt_key(arg, 1, 1); }
  else if(!strcmp(cmd, "keydown")){ nt_key(arg, 1, 0); }
  else if(!strcmp(cmd, "keyup")){ nt_key(arg, 0, 1); }
  else if(!strcmp(cmd, "type")){ const char *s = arg; while(*s){ int k = 1; unsigned char u = (unsigned char)*s; if(u >= 0xf0) k = 4; else if(u >= 0xe0) k = 3; else if(u >= 0xc0) k = 2; char t[8]; memcpy(t, s, (size_t)k); t[k] = 0; nt_key(t, 1, 1); s += k; } }
  else if(!strcmp(cmd, "size")){ if(sscanf(arg, "%d %d", &a, &b) == 2){ NEv r; memset(&r, 0, sizeof r); r.t = NE_RESIZE; r.x = a; r.y = b; nt_push(&r); } }
  else if(!strcmp(cmd, "shot")){ snprintf(NT.shotf, sizeof NT.shotf, "%s", arg); NT.shot = 1; }
  else if(!strcmp(cmd, "close")){ NEv r; memset(&r, 0, sizeof r); r.t = NE_CLOSE; nt_push(&r); }
  return 1;
}
static void nt_save(void){
  if(!NT.last) return; FB f; f.w = NT.w; f.h = NT.h; f.d = xm((size_t)NT.w * NT.h * 3);
  for(size_t i = 0; i < (size_t)NT.w * NT.h; i++){ uint32_t v = NT.last[i]; f.d[i * 3] = (unsigned char)(v >> 16); f.d[i * 3 + 1] = (unsigned char)(v >> 8); f.d[i * 3 + 2] = (unsigned char)v; }
  fb_png(&f, NT.shotf); free(f.d);
}
static int nt_poll(NEv *e, int ms){
  for(;;){
    if(NT.qh < NT.qn){ *e = NT.q[NT.qh++]; if(NT.qh == NT.qn) NT.qh = NT.qn = 0; return 1; }
    if(NT.shot == 1){ NT.shot = 2; NT.shotb = NT.blits; memset(e, 0, sizeof *e); e->t = NE_EXPOSE; return 1; }
    if(NT.shot == 2){ if(NT.blits == NT.shotb){ if(ms) usleep((unsigned)ms * 1000); return 0; } nt_save(); NT.shot = 0; continue; }
    double t = now(); if(t < NT.until){ if(ms){ double r = (NT.until - t) * 1000; usleep((unsigned)((r < ms ? r : ms) * 1000)); } return 0; }
    if(!nt_cmd()){ if(ms) usleep((unsigned)ms * 1000); return 0; }
  }
}
static void nt_blit(const uint32_t *px, int w, int h){ NT.last = xr(NT.last, (size_t)w * h * 4); memcpy(NT.last, px, (size_t)w * h * 4); NT.w = w; NT.h = h; NT.blits++; }
static NBack NB_TEST = { "test", nt_open, nt_poll, nt_blit, NULL, NULL, 1 };

#if defined(__linux__) && defined(__has_include)
#if __has_include(<linux/fb.h>) && __has_include(<linux/input.h>)
#define NW_HAVE_FBDEV 1
/* ---- backend: Linux framebuffer (/dev/fb0) + evdev (/dev/input/event*): works with no X server at all, e.g. a bare console on a Raspberry Pi. US keyboard layout. ---- */
#include <linux/fb.h>
#include <linux/input.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <poll.h>
#define LEV_KEY 0x01   /* = EV_KEY of the kernel */
#undef EV_KEY   /* linux/input.h would silently redefine the interpreter's own EV_KEY enum constant */
static struct { int fd, kfd, w, h, bpp, stride, ro, go, bo, rl, gl, bl; unsigned char *map; size_t len; int ev[16], evabs[16], nev; struct input_absinfo ax[16], ay[16]; int mx, my, btn, shift, ctrl, alt, caps, moved, kdset; NEv oq[16]; int nq, qh; } FK;
static void fk_close(void){ if(FK.kfd >= 0 && FK.kdset){ ioctl(FK.kfd, 0x4B3A, 0); FK.kdset = 0; } if(FK.map){ munmap(FK.map, FK.len); FK.map = NULL; } if(FK.fd > 0){ close(FK.fd); FK.fd = -1; } for(int i = 0; i < FK.nev; i++) close(FK.ev[i]); FK.nev = 0; if(FK.kfd >= 0){ close(FK.kfd); FK.kfd = -1; } }
static int fk_testbit(const unsigned long *a, int bit){ return (a[bit / (8 * (int)sizeof(long))] >> (bit % (8 * (int)sizeof(long)))) & 1; }
static int fk_open(int *w, int *h, const char *title){
  (void)title; FK.fd = -1; FK.kfd = -1; const char *dev = getenv("LOGL_FBDEV"); if(!dev) dev = "/dev/fb0";
  FK.fd = open(dev, O_RDWR); if(FK.fd < 0) return 0;
  struct fb_var_screeninfo v; struct fb_fix_screeninfo f; if(ioctl(FK.fd, FBIOGET_VSCREENINFO, &v) || ioctl(FK.fd, FBIOGET_FSCREENINFO, &f)){ fk_close(); return 0; }
  if(v.bits_per_pixel != 32 && v.bits_per_pixel != 16){ fk_close(); return 0; }
  FK.w = (int)v.xres; FK.h = (int)v.yres; FK.bpp = (int)v.bits_per_pixel; FK.stride = (int)f.line_length; FK.ro = (int)v.red.offset; FK.go = (int)v.green.offset; FK.bo = (int)v.blue.offset; FK.rl = (int)v.red.length; FK.gl = (int)v.green.length; FK.bl = (int)v.blue.length;
  FK.len = (size_t)f.line_length * v.yres_virtual; FK.map = mmap(NULL, FK.len, PROT_READ | PROT_WRITE, MAP_SHARED, FK.fd, 0); if(FK.map == MAP_FAILED){ FK.map = NULL; fk_close(); return 0; }
  for(int i = 0; i < 32 && FK.nev < 16; i++){
    char p[48]; snprintf(p, sizeof p, "/dev/input/event%d", i); int fd = open(p, O_RDONLY | O_NONBLOCK); if(fd < 0) continue;
    unsigned long ev[(EV_MAX + 8 * sizeof(long)) / (8 * sizeof(long))], key[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))], rel[(REL_MAX + 8 * sizeof(long)) / (8 * sizeof(long))], ab[(ABS_MAX + 8 * sizeof(long)) / (8 * sizeof(long))];
    memset(ev, 0, sizeof ev); memset(key, 0, sizeof key); memset(rel, 0, sizeof rel); memset(ab, 0, sizeof ab);
    ioctl(fd, EVIOCGBIT(0, sizeof ev), ev); ioctl(fd, EVIOCGBIT(LEV_KEY, sizeof key), key); ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel); ioctl(fd, EVIOCGBIT(EV_ABS, sizeof ab), ab);
    int kb = fk_testbit(ev, LEV_KEY) && fk_testbit(key, KEY_A), ms = fk_testbit(ev, EV_REL) && fk_testbit(rel, REL_X), ab2 = fk_testbit(ev, EV_ABS) && fk_testbit(ab, ABS_X) && fk_testbit(key, BTN_LEFT);
    if(!kb && !ms && !ab2){ close(fd); continue; }
    FK.evabs[FK.nev] = ab2 && !ms; if(FK.evabs[FK.nev]){ ioctl(fd, EVIOCGABS(ABS_X), &FK.ax[FK.nev]); ioctl(fd, EVIOCGABS(ABS_Y), &FK.ay[FK.nev]); }
    FK.ev[FK.nev++] = fd;
  }
  if(!FK.nev){ fk_close(); return 0; }
  { const char *tt[] = {"/dev/tty0", "/dev/console", NULL}; for(int i = 0; tt[i] && FK.kfd < 0; i++) FK.kfd = open(tt[i], O_RDWR); if(FK.kfd >= 0 && ioctl(FK.kfd, 0x4B3A, 1) == 0) FK.kdset = 1; }
  atexit(fk_close); *w = FK.w; *h = FK.h; FK.mx = FK.w / 2; FK.my = FK.h / 2; return 1;
}
static void fk_push(const NEv *e){ if(FK.nq < 16) FK.oq[FK.nq++] = *e; }
static void fk_key(int code, int val){
  static const char *LO = "\0\0" "1234567890-=\0\0qwertyuiop[]\0\0asdfghjkl;'`\0\\zxcvbnm,./", *HI = "\0\0" "!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?";
  static const struct { int c; const char *n; } SP[] = { {1, "Escape"}, {14, "Backspace"}, {15, "Tab"}, {28, "Enter"}, {96, "Enter"}, {29, "Control"}, {97, "Control"}, {42, "Shift"}, {54, "Shift"}, {56, "Alt"}, {100, "AltGraph"}, {58, "CapsLock"}, {102, "Home"}, {103, "ArrowUp"}, {104, "PageUp"}, {105, "ArrowLeft"}, {106, "ArrowRight"}, {107, "End"}, {108, "ArrowDown"}, {109, "PageDown"}, {110, "Insert"}, {111, "Delete"}, {125, "Meta"}, {126, "Meta"}, {0, NULL} };
  int down = val != 0; if(val == 2) down = 1;
  if(code == 42 || code == 54) FK.shift = val != 0; if(code == 29 || code == 97) FK.ctrl = val != 0; if(code == 56 || code == 100) FK.alt = val != 0; if(code == 58 && val == 1) FK.caps = !FK.caps;
  if(code >= BTN_MOUSE && code <= BTN_MIDDLE){ if(val == 2) return; int b = code == BTN_LEFT ? 0 : code == BTN_MIDDLE ? 1 : 2; FK.btn = (FK.btn & ~(1 << (code == BTN_LEFT ? 0 : code == BTN_RIGHT ? 1 : 2))) | (val ? 1 << (code == BTN_LEFT ? 0 : code == BTN_RIGHT ? 1 : 2) : 0);
    NEv e; memset(&e, 0, sizeof e); e.t = val ? NE_DOWN : NE_UP; e.x = FK.mx; e.y = FK.my; e.b = b; fk_push(&e); return; }
  NEv e; memset(&e, 0, sizeof e); e.t = NE_KEY; e.b = down; e.mods = (FK.shift ? NM_SHIFT : 0) | (FK.ctrl ? NM_CTRL : 0) | (FK.alt ? NM_ALT : 0);
  if(code >= 59 && code <= 68){ snprintf(e.key, sizeof e.key, "F%d", code - 58); fk_push(&e); return; }
  if(code == 87 || code == 88){ snprintf(e.key, sizeof e.key, "F%d", code - 76); fk_push(&e); return; }
  for(int i = 0; SP[i].n; i++) if(SP[i].c == code){ snprintf(e.key, sizeof e.key, "%s", SP[i].n); fk_push(&e); return; }
  int ch = 0; if(code == 57) ch = ' '; else if(code >= 2 && code <= 53){ ch = (unsigned char)((FK.shift ? HI : LO)[code]); if(ch && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) && FK.caps) ch ^= 32; }
  if(!ch) return; e.key[0] = (char)ch; fk_push(&e);
  if(val && !FK.ctrl && !FK.alt){ NEv c = e; c.t = NE_CHAR; c.b = 0; c.txt[0] = (char)ch; c.txt[1] = 0; fk_push(&c); }
}
static int fk_poll(NEv *e, int ms){
  for(;;){
    if(FK.qh < FK.nq){ *e = FK.oq[FK.qh++]; if(FK.qh == FK.nq) FK.qh = FK.nq = 0; return 1; }
    struct pollfd pf[16]; for(int i = 0; i < FK.nev; i++){ pf[i].fd = FK.ev[i]; pf[i].events = POLLIN; pf[i].revents = 0; }
    if(poll(pf, (nfds_t)FK.nev, ms) <= 0) return 0; ms = 0;
    for(int i = 0; i < FK.nev; i++) if(pf[i].revents & POLLIN){
      struct input_event ie[32]; ssize_t n = read(FK.ev[i], ie, sizeof ie); if(n < 0) continue;
      for(int k = 0; k < (int)(n / (ssize_t)sizeof ie[0]); k++){
        struct input_event *q = &ie[k];
        if(q->type == LEV_KEY) fk_key(q->code, q->value);
        else if(q->type == EV_REL){ if(q->code == REL_X){ FK.mx += q->value; FK.moved = 1; } else if(q->code == REL_Y){ FK.my += q->value; FK.moved = 1; } else if(q->code == REL_WHEEL){ NEv w; memset(&w, 0, sizeof w); w.t = NE_WHEEL; w.x = FK.mx; w.y = FK.my; w.b = q->value < 0 ? 1 : -1; fk_push(&w); } }
        else if(q->type == EV_ABS && FK.evabs[i]){ if(q->code == ABS_X){ int r = FK.ax[i].maximum - FK.ax[i].minimum; FK.mx = r > 0 ? (int)((long long)(q->value - FK.ax[i].minimum) * (FK.w - 1) / r) : 0; FK.moved = 1; } else if(q->code == ABS_Y){ int r = FK.ay[i].maximum - FK.ay[i].minimum; FK.my = r > 0 ? (int)((long long)(q->value - FK.ay[i].minimum) * (FK.h - 1) / r) : 0; FK.moved = 1; } }
        else if(q->type == EV_SYN && FK.moved){ if(FK.mx < 0) FK.mx = 0; if(FK.my < 0) FK.my = 0; if(FK.mx >= FK.w) FK.mx = FK.w - 1; if(FK.my >= FK.h) FK.my = FK.h - 1; NEv m; memset(&m, 0, sizeof m); m.t = NE_MOVE; m.x = FK.mx; m.y = FK.my; m.b = FK.btn; fk_push(&m); FK.moved = 0; }
      }
    }
  }
}
static void fk_blit(const uint32_t *px, int w, int h){
  int cw = w < FK.w ? w : FK.w, ch = h < FK.h ? h : FK.h;
  for(int y = 0; y < ch; y++){
    const uint32_t *s = px + (size_t)y * w; unsigned char *d = FK.map + (size_t)y * FK.stride;
    if(FK.bpp == 32 && FK.ro == 16 && FK.go == 8 && FK.bo == 0) memcpy(d, s, (size_t)cw * 4);
    else if(FK.bpp == 32) for(int x = 0; x < cw; x++){ uint32_t v = s[x]; ((uint32_t *)d)[x] = (((v >> 16) & 255) << FK.ro) | (((v >> 8) & 255) << FK.go) | ((v & 255) << FK.bo); }
    else for(int x = 0; x < cw; x++){ uint32_t v = s[x]; ((uint16_t *)d)[x] = (uint16_t)(((((v >> 16) & 255) >> (8 - FK.rl)) << FK.ro) | ((((v >> 8) & 255) >> (8 - FK.gl)) << FK.go) | (((v & 255) >> (8 - FK.bl)) << FK.bo)); }
  }
}
static NBack NB_FB = { "framebuffer", fk_open, fk_poll, fk_blit, NULL, fk_close, 1 };
#endif
#endif

#ifdef _WIN32
/* ---- backend: Win32 (GDI). The window lives in its own thread with its own message loop; gdi32 is loaded at run time so no extra -lgdi32 is needed. ---- */
static struct { HWND hw; HANDLE ev, ready; CRITICAL_SECTION cs; NEv q[256]; int qh, qt; uint32_t *px; int pw, ph, ow, oh, ok; wchar_t title[200]; int dead; int (WINAPI *sdib)(HDC, int, int, DWORD, DWORD, int, int, UINT, UINT, const void *, const BITMAPINFO *, UINT); } WB;
static void wb_push(const NEv *e){ EnterCriticalSection(&WB.cs); int n = (WB.qt + 1) % 256; if(n != WB.qh){ WB.q[WB.qt] = *e; WB.qt = n; } LeaveCriticalSection(&WB.cs); SetEvent(WB.ev); }
static int wb_mods(void){ return ((GetKeyState(VK_SHIFT) & 0x8000) ? NM_SHIFT : 0) | ((GetKeyState(VK_CONTROL) & 0x8000) ? NM_CTRL : 0) | ((GetKeyState(VK_MENU) & 0x8000) ? NM_ALT : 0); }
static int wb_utf8(unsigned cp, char *o){ if(cp < 0x80){ o[0] = (char)cp; o[1] = 0; return 1; } if(cp < 0x800){ o[0] = (char)(0xc0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 63)); o[2] = 0; return 2; } o[0] = (char)(0xe0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63)); o[3] = 0; return 3; }
static const char *wb_vkname(WPARAM vk){
  switch(vk){
  case VK_BACK: return "Backspace"; case VK_TAB: return "Tab"; case VK_RETURN: return "Enter"; case VK_ESCAPE: return "Escape"; case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "Shift";
  case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "Control"; case VK_MENU: case VK_LMENU: return "Alt"; case VK_RMENU: return "AltGraph"; case VK_CAPITAL: return "CapsLock"; case VK_LWIN: case VK_RWIN: return "Meta";
  case VK_PRIOR: return "PageUp"; case VK_NEXT: return "PageDown"; case VK_END: return "End"; case VK_HOME: return "Home"; case VK_LEFT: return "ArrowLeft"; case VK_UP: return "ArrowUp"; case VK_RIGHT: return "ArrowRight"; case VK_DOWN: return "ArrowDown";
  case VK_INSERT: return "Insert"; case VK_DELETE: return "Delete"; case VK_MULTIPLY: return "*"; case VK_ADD: return "+"; case VK_SUBTRACT: return "-"; case VK_DECIMAL: return "."; case VK_DIVIDE: return "/"; case VK_APPS: return "ContextMenu"; case VK_PAUSE: return "Pause"; case VK_NUMLOCK: return "NumLock"; case VK_SCROLL: return "ScrollLock";
  } return NULL;
}
static void wb_key(WPARAM vk, LPARAM lp, int down){
  NEv e; memset(&e, 0, sizeof e); e.t = NE_KEY; e.b = down; e.mods = wb_mods();
  if(vk >= VK_F1 && vk <= VK_F12){ snprintf(e.key, sizeof e.key, "F%d", (int)(vk - VK_F1 + 1)); wb_push(&e); return; }
  if(vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9){ e.key[0] = (char)('0' + (vk - VK_NUMPAD0)); wb_push(&e); return; }
  if(vk == VK_SHIFT){ UINT sc = (UINT)((lp >> 16) & 255); vk = MapVirtualKey(sc, 3 /* MAPVK_VSC_TO_VK_EX */); }
  const char *nm = wb_vkname(vk); if(nm){ snprintf(e.key, sizeof e.key, "%s", nm); wb_push(&e); return; }
  BYTE ks[256]; GetKeyboardState(ks); wchar_t wc[4] = {0}; int n = ToUnicode((UINT)vk, (UINT)((lp >> 16) & 255), ks, wc, 4, 4);
  if(n >= 1 && wc[0] >= 32 && wc[0] != 127){ wb_utf8(wc[0], e.key); wb_push(&e); }
}
static LRESULT CALLBACK wb_proc(HWND h, UINT m, WPARAM w, LPARAM l){
  NEv e; memset(&e, 0, sizeof e);
  switch(m){
  case WM_PAINT: {
    PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); EnterCriticalSection(&WB.cs);
    if(WB.px && WB.sdib){ BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = WB.pw; bi.bmiHeader.biHeight = -WB.ph; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
      WB.sdib(dc, 0, 0, (DWORD)WB.pw, (DWORD)WB.ph, 0, 0, 0, (UINT)WB.ph, WB.px, &bi, 0 /* DIB_RGB_COLORS */); }
    LeaveCriticalSection(&WB.cs); EndPaint(h, &ps); return 0; }
  case WM_ERASEBKGND: return 1;
  case WM_MOUSEMOVE: e.t = NE_MOVE; e.x = (short)LOWORD(l); e.y = (short)HIWORD(l); e.b = ((w & MK_LBUTTON) ? 1 : 0) | ((w & MK_RBUTTON) ? 2 : 0) | ((w & MK_MBUTTON) ? 4 : 0); wb_push(&e); return 0;
  case WM_LBUTTONDOWN: case WM_MBUTTONDOWN: case WM_RBUTTONDOWN: SetCapture(h); e.t = NE_DOWN; e.x = (short)LOWORD(l); e.y = (short)HIWORD(l); e.b = m == WM_LBUTTONDOWN ? 0 : m == WM_MBUTTONDOWN ? 1 : 2; wb_push(&e); return 0;
  case WM_LBUTTONUP: case WM_MBUTTONUP: case WM_RBUTTONUP: if(!(w & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON))) ReleaseCapture(); e.t = NE_UP; e.x = (short)LOWORD(l); e.y = (short)HIWORD(l); e.b = m == WM_LBUTTONUP ? 0 : m == WM_MBUTTONUP ? 1 : 2; wb_push(&e); return 0;
  case WM_MOUSEWHEEL: { POINT p; p.x = (short)LOWORD(l); p.y = (short)HIWORD(l); ScreenToClient(h, &p); e.t = NE_WHEEL; e.x = p.x; e.y = p.y; e.b = (short)HIWORD(w) < 0 ? 1 : -1; wb_push(&e); return 0; }
  case WM_KEYDOWN: wb_key(w, l, 1); return 0;
  case WM_KEYUP: wb_key(w, l, 0); return 0;
  case WM_SYSKEYDOWN: if(w == VK_F4) break; wb_key(w, l, 1); return 0;
  case WM_SYSKEYUP: if(w == VK_F4) break; wb_key(w, l, 0); return 0;
  case WM_CHAR: if(w >= 32 && w != 127 && !(GetKeyState(VK_CONTROL) & 0x8000 && !(GetKeyState(VK_MENU) & 0x8000))){ if(w >= 0xd800 && w < 0xe000) return 0; e.t = NE_CHAR; wb_utf8((unsigned)w, e.txt); wb_push(&e); } return 0;
  case WM_SIZE: if(w != SIZE_MINIMIZED && LOWORD(l) > 0 && HIWORD(l) > 0){ e.t = NE_RESIZE; e.x = LOWORD(l); e.y = HIWORD(l); wb_push(&e); } return 0;
  case WM_CLOSE: e.t = NE_CLOSE; wb_push(&e); return 0;
  case WM_APP: DestroyWindow(h); return 0;
  case WM_DESTROY: PostQuitMessage(0); return 0;
  }
  return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI wb_thread(LPVOID a){
  (void)a; WNDCLASSW wc; memset(&wc, 0, sizeof wc); wc.lpfnWndProc = wb_proc; wc.hInstance = GetModuleHandle(NULL); wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.lpszClassName = L"LoglWindow"; wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
  RegisterClassW(&wc); RECT r = {0, 0, WB.ow, WB.oh}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  WB.hw = CreateWindowExW(0, L"LoglWindow", WB.title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
  WB.ok = WB.hw != NULL; SetEvent(WB.ready); if(!WB.ok) return 0;
  MSG msg; while(GetMessage(&msg, NULL, 0, 0) > 0){ TranslateMessage(&msg); DispatchMessage(&msg); }
  WB.dead = 1; return 0;
}
static int wb_open(int *w, int *h, const char *title){
  InitializeCriticalSection(&WB.cs); WB.ev = CreateEvent(NULL, FALSE, FALSE, NULL); WB.ready = CreateEvent(NULL, TRUE, FALSE, NULL); WB.ow = *w; WB.oh = *h;
  MultiByteToWideChar(CP_UTF8, 0, title, -1, WB.title, 199); { HMODULE g = LoadLibraryA("gdi32.dll"); if(g) WB.sdib = (void *)GetProcAddress(g, "SetDIBitsToDevice"); if(!WB.sdib) return 0; }
  { HMODULE u = LoadLibraryA("user32.dll"); if(u){ BOOL (WINAPI *dpi)(void) = (void *)GetProcAddress(u, "SetProcessDPIAware"); if(dpi) dpi(); } }
  HANDLE t = CreateThread(NULL, 0, wb_thread, NULL, 0, NULL); if(!t) return 0; CloseHandle(t); WaitForSingleObject(WB.ready, 10000); return WB.ok;
}
static int wb_poll(NEv *e, int ms){
  for(;;){
    EnterCriticalSection(&WB.cs); if(WB.qh != WB.qt){ *e = WB.q[WB.qh]; WB.qh = (WB.qh + 1) % 256; LeaveCriticalSection(&WB.cs); return 1; } LeaveCriticalSection(&WB.cs);
    if(ms <= 0) return 0; if(WB.dead){ Sleep((DWORD)ms); return 0; } WaitForSingleObject(WB.ev, (DWORD)ms); ms = 0;
  }
}
static void wb_blit(const uint32_t *px, int w, int h){ EnterCriticalSection(&WB.cs); if(w != WB.pw || h != WB.ph){ WB.px = xr(WB.px, (size_t)w * h * 4); WB.pw = w; WB.ph = h; } memcpy(WB.px, px, (size_t)w * h * 4); LeaveCriticalSection(&WB.cs); InvalidateRect(WB.hw, NULL, FALSE); }
static void wb_beep(double f, double ms){ if(ms > 1000) ms = 1000; if(f < 37) f = 37; if(f > 32767) f = 32767; Beep((DWORD)f, (DWORD)ms); }
static void wb_close(void){ if(WB.hw && !WB.dead) PostMessage(WB.hw, WM_APP, 0, 0); }
static NBack NB_WIN = { "win32", wb_open, wb_poll, wb_blit, wb_beep, wb_close, 0 };
#endif

#ifdef LOGL_BARE
/* ---- backend: the machine itself (the bare-metal OS): the kernel's framebuffer + PS/2 keyboard and mouse. The compositor draws the cursor. ---- */
int hal_screen(int *w, int *h); void hal_present(const uint32_t *px, int w, int h); int hal_key_pop(char *key16, int *down);
int hal_mouse_pop(int *kind, int *x, int *y, int *b); void hal_beep(double f, double ms); void hal_screen_release(void); void hal_cursor(int x, int y);
static struct { int w, h, mods, btn, mx, my; NEv oq[24]; int nq, qh; } BK;
static int bk_open(int *w, int *h, const char *title){ (void)title; if(!hal_screen(&BK.w, &BK.h)) return 0; *w = BK.w; *h = BK.h; BK.mods = BK.btn = BK.nq = BK.qh = 0; BK.mx = BK.w / 2; BK.my = BK.h / 2; return 1; }
static void bk_close(void){ hal_screen_release(); }
static void bk_push(const NEv *e){ if(e->t == NE_MOVE && BK.nq > BK.qh && BK.oq[BK.nq - 1].t == NE_MOVE){ BK.oq[BK.nq - 1] = *e; return; } if(BK.nq < 24) BK.oq[BK.nq++] = *e; }   /* moves are merged: only the latest matters */
static void bk_pump(void){
  char k[16]; int d, kind, x, y, b;
  while(hal_key_pop(k, &d)){
    int m = !strcmp(k, "Shift") ? NM_SHIFT : !strcmp(k, "Control") ? NM_CTRL : !strcmp(k, "Alt") ? NM_ALT : 0; if(m){ if(d) BK.mods |= m; else BK.mods &= ~m; }
    NEv e; memset(&e, 0, sizeof e); e.t = NE_KEY; e.b = d; e.mods = BK.mods; snprintf(e.key, sizeof e.key, "%s", k); bk_push(&e);
    if(d && k[0] && !k[1] && !(BK.mods & (NM_CTRL | NM_ALT))){ NEv c = e; c.t = NE_CHAR; c.b = 0; c.txt[0] = k[0]; c.txt[1] = 0; bk_push(&c); }
  }
  while(hal_mouse_pop(&kind, &x, &y, &b)){
    NEv e; memset(&e, 0, sizeof e); e.x = BK.mx = x; e.y = BK.my = y;
    if(kind == 0){ e.t = NE_MOVE; e.b = BK.btn; } else { int bi = b == 2 ? 2 : b == 3 ? 1 : 0; int bit = bi == 0 ? 1 : bi == 2 ? 2 : 4; if(kind == 1) BK.btn |= bit; else BK.btn &= ~bit; e.t = kind == 1 ? NE_DOWN : NE_UP; e.b = bi; }
    hal_cursor(x, y); bk_push(&e);
  }
}
static int bk_poll(NEv *e, int ms){
  double end = now() + ms / 1000.0;
  for(;;){
    if(BK.qh >= BK.nq){ BK.qh = BK.nq = 0; bk_pump(); }
    if(BK.qh < BK.nq){ *e = BK.oq[BK.qh++]; return 1; }
    if(now() >= end) return 0;
    usleep(2000);
  }
}
static void bk_blit(const uint32_t *px, int w, int h){ hal_present(px, w, h); }
static void bk_beep(double f, double ms){ hal_beep(f, ms); }
static NBack NB_BARE = { "bare-metal", bk_open, bk_poll, bk_blit, bk_beep, bk_close, 0, 1 };
#endif

/* ---- choosing and starting the backend ---- */
static NBack *nw_pick(const char *want){
  if(want && !strcmp(want, "test")) return &NB_TEST;
  if(getenv("LOGL_NW_SCRIPT") && (!want || !*want)) return &NB_TEST;
#ifdef LOGL_BARE
  if(!(want && !strcmp(want, "none")) && !getenv("LOGL_NW_SCRIPT")) return &NB_BARE;
#endif
#ifdef _WIN32
  return &NB_WIN;
#else
  int wantfb = want && !strcmp(want, "fb");
  if(!wantfb && getenv("DISPLAY") && *getenv("DISPLAY")) return &NB_X11;
  #ifdef NW_HAVE_FBDEV
  if(wantfb || S.nwforce || isatty(0) || os_initmode) return &NB_FB;
  #endif
  return NULL;
#endif
}
static const char *nw_name(void){ return NS.back ? NS.back->name : "?"; }
static int nw_start(void){
  const char *want = getenv("LOGL_WINDOW_BACKEND"); NBack *B = nw_pick(want); if(!B) return 0;
  { const char *k = getenv("LOGL_NW_KIOSK"); NS.bar = (S.kiosk || os_kiosk() || (k && *k && *k != '0')) ? 0 : 34; }
  int w = 960, h = 640; if(S.fb){ w = S.fb->w > 640 ? S.fb->w : 640; h = (S.fb->h > 400 ? S.fb->h : 400) + NBAR; }
  if(!B->open(&w, &h, "Logl")) return 0;
  NS.back = B; NW_W = w; NW_H = h; NP = xm((size_t)w * h * sizeof(uint32_t)); memset(NP, 0, (size_t)w * h * sizeof(uint32_t)); NS.up = 1;
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, 1 << 20);
  pthread_create(&th, &at, nw_main, NULL); return 1;
}
/*NW-END*/

/* ================================================================ libraries: built-in ones + Log libraries found on disk */
static const char *LEXT[] = {".log+", ".log-", ".log++", ".logall", NULL};
static int file_ok(const char *p){ struct stat st; return !stat(p, &st) && S_ISREG(st.st_mode); }
static char *exe_dir(void){
  char buf[4096]; buf[0] = 0;
#ifdef _WIN32
  { DWORD n = GetModuleFileNameA(NULL, buf, sizeof buf); if(!n || n >= sizeof buf) buf[0] = 0; }
#elif defined(__APPLE__)
  { uint32_t sz = sizeof buf; if(_NSGetExecutablePath(buf, &sz)) buf[0] = 0; }
#else
  { ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1); if(n > 0) buf[n] = 0; else buf[0] = 0; }
#endif
  if(!buf[0] && S.argv0) snprintf(buf, sizeof buf, "%s", S.argv0);
  fixslash(buf); char *d = pdirname(buf); if(!*d){ free(d); d = xs("."); } return d;
}
/* directories searched for libraries: 1 = relative to the program root, 0 = absolute */
static void lib_dirs(SV *dirs, SV *rel){
  svp(dirs, xs("libs")); svp(rel, xs("1")); svp(dirs, xs(".")); svp(rel, xs("1"));
  char *ed = exe_dir(); Buf b = {0}; bs(&b, ed); bs(&b, "/libs"); svp(dirs, btake(&b)); svp(rel, xs("0")); svp(dirs, ed); svp(rel, xs("0"));
  const char *env = getenv("LOGL_LIBS");
  if(env && *env){
#ifdef _WIN32
    const char dl = ';';
#else
    const char dl = ':';
#endif
    char *cp = xs(env); char *p = cp;
    while(p){ char *e = strchr(p, dl); if(e) *e = 0; if(*p){ char *q = xs(p); fixslash(q); svp(dirs, q); svp(rel, xs("0")); } p = e ? e + 1 : NULL; }
    free(cp);
  }
}
static char *find_lib(const char *name){
  SV dirs = {0}, rel = {0}; lib_dirs(&dirs, &rel);
  for(int i = 0; i < dirs.n; i++) for(int j = 0; LEXT[j]; j++){
    Buf b = {0}; bs(&b, dirs.v[i]); bc(&b, '/'); bs(&b, name); bs(&b, LEXT[j]); char *cand = btake(&b);
    char *probe = rel.v[i][0] == '1' ? pjoin(S.root_dir, cand) : xs(cand);
    int ok = file_ok(probe); free(probe);
    if(ok) return cand;
    free(cand);
  }
  return NULL;
}
static int is_builtin_lib(const char *name){
  char lo[128]; snprintf(lo, sizeof lo, "%s", name); for(char *c = lo; *c; c++) *c = (char)tolower((unsigned char)*c);
  return !strcmp(lo, "g3d") || !strcmp(lo, "graphics3d") || !strcmp(lo, "2ddynamics") || !strcmp(lo, "dyn2d") || !strcmp(lo, "ui") || !strcmp(lo, "uivisuals") || !strcmp(lo, "storage");
}
static int use_lib(Scope *sc, const char *name){
  char m[300];
  if(is_builtin_lib(name)){ win_ensure(); snprintf(m, sizeof m, "[lib] %s loaded from silicon", name); out(m); return ST_OK; }
  char *f = find_lib(name);
  if(!f){ snprintf(m, sizeof m, "[lib] WARNING: library '%s' not found (looked in libs/, the program folder, <logl folder>/libs and LOGL_LIBS)", name); out(m); return ST_OK; }
  SL *nodes = load(f, "host"); Scope *top = stop_(sc);
  reg_defs(nodes, top, top); char *p0 = S.path; S.path = pdirname(f);
  int st = ex(nodes, sc); S.path = p0; return st;
}
static int pkg_cmd(int argc, char **argv){
  static const struct { const char *n, *alias, *d; } CAT[] = {
    {"Graphics3D", "G3D", "Software 3D engine: cube, sphere, torus and pyramid, camera with lookAt, light with shininess, hidden faces and depth sorting. Log+ and Log- (Log++ has no screen)."},
    {"UIVisuals", "UI", "Buttons, labels, sliders, checkboxes and text boxes. Log+ and #+ lines of mixed files only."},
    {"Storage", "", "Save and load data between runs with Store:Save and Store:Load. All variants."},
    {"2DDynamics", "Dyn2D", "2D graphics: all the classic Screen:* commands plus Dyn2D: sprites, physics, tweens and collisions (Dyn2D is new: not in the web Log OS)."},
    {NULL, NULL, NULL}};
  const char *sub = argc > 2 ? argv[2] : "list", *name = argc > 3 ? argv[3] : NULL;
  if(!strcmp(sub, "list")){
    for(int i = 0; CAT[i].n; i++) printf("[built in] %s%s%s%s\n   %s\n", CAT[i].n, *CAT[i].alias ? " (" : "", CAT[i].alias, *CAT[i].alias ? ")" : "", CAT[i].d);
    S.root_dir = xs("."); SV dirs = {0}, rel = {0}; lib_dirs(&dirs, &rel); int any = 0;
    for(int i = 0; i < dirs.n; i++){
      if(!strcmp(dirs.v[i], ".")) continue;
      char *p = rel.v[i][0] == '1' ? pjoin(S.root_dir, dirs.v[i]) : xs(dirs.v[i]); DIR *d = opendir(p);
      if(d){ struct dirent *e; while((e = readdir(d))){ size_t l = strlen(e->d_name);
          for(int j = 0; LEXT[j]; j++){ size_t el = strlen(LEXT[j]); if(l > el && !strcmp(e->d_name + l - el, LEXT[j])){ if(!any){ puts("Libraries found on disk:"); any = 1; } printf("  %.*s   (%s/%s)\n", (int)(l - el), e->d_name, p, e->d_name); } } }
        closedir(d); }
      free(p);
    }
    if(!any) puts("Your own libraries: put NAME.log+ in a 'libs' folder (next to your program or next to logl) and use it with  Use:NAME");
    return 0;
  }
  if((!strcmp(sub, "install") || !strcmp(sub, "remove") || !strcmp(sub, "info")) && name){
    for(int i = 0; CAT[i].n; i++) if(!strcasecmp(name, CAT[i].n) || (*CAT[i].alias && !strcasecmp(name, CAT[i].alias))){
      if(!strcmp(sub, "info")) printf("%s: %s\n", CAT[i].n, CAT[i].d);
      else if(!strcmp(sub, "install")) printf("%s is built in: nothing to install\n", CAT[i].n);
      else printf("%s is built in and cannot be removed\n", CAT[i].n);
      return 0;
    }
    if(!strcmp(sub, "install")){ char *ed = exe_dir(); printf("To add the library '%s': copy %s.log+ into a 'libs' folder next to your program, or into %s/libs\nthen use it in your code with  Use:%s\n", name, name, ed, name); return 0; }
    printf("package not found: %s. Use: pkg list\n", name); return 1;
  }
  puts("usage: logl pkg list | install <name> | remove <name> | info <name>"); return 1;
}

/* ---------------------------------------------------------------- ejecucion */
static int lp(SL *b, Scope *sc){ /* 0 sigue, -1 break consumido, >0 propagar */
  int st = ex(b, sc);
  if(st == ST_BRK) return -1; if(st == ST_CNT || st == ST_OK) return 0; return st;
}
/* ---------------------------------------------------------------- v2.2: bytecode VM
 * Every statement list (SL) is compiled the first time it runs into a Chunk of Ins (a stack machine). What is compiled: expressions, Var/Set (plain forms),
 * If/ElseIf/Else, While, Repeat, For, Break, Continue, Return. Every other instruction is executed by OP_STMT, which calls the same one() as before, so
 * its behavior, its error messages and its line numbers are unchanged. Anything the compiler cannot compile safely (an invalid expression, a missing argument,
 * Text; options...) also becomes OP_STMT, so the error shows up at run time at the right moment, exactly like in the tree walker.
 * The old tree walker is still here (ex_tree): --no-bytecode or LOGL_NO_BYTECODE=1 selects it, which is how the two engines are compared in the tests. */
static int g_bc = 1;

enum { OP_STMT, OP_LINE, OP_PRE, OP_NUM, OP_STR, OP_UND, OP_LOAD, OP_UN, OP_BIN, OP_JF, OP_JMP, OP_JAND, OP_JOR, OP_JNC, OP_JFP, OP_MEMBER, OP_INDEX, OP_TREE,
       OP_SETCHK, OP_SETV, OP_VARD, OP_RET, OP_RETV, OP_FORINIT, OP_FORTEST, OP_FORSET, OP_FORSTEP, OP_REPINIT, OP_REPTEST, OP_REPSTEP };
typedef struct { int op, a, b; union { void *p; double d; } u; } Ins;
typedef struct { Scope *sc; Dict *d; unsigned long long ep; int idx; const char *name; Node *n; int kind; } IC;   /* inline cache of one variable access site */
typedef struct Chunk { Ins *c; int n, cap, cur, maxstk, nreg; } Chunk;
typedef struct Loop { int *bp, *cp; int nb, cb, nc, cc; struct Loop *up; } Loop;   /* pending Break / Continue jumps of the loop being compiled */

static int emit(Chunk *c, int op, int a, int b, void *p){
  if(c->n == c->cap){ c->cap = c->cap ? c->cap * 2 : 32; c->c = xr(c->c, c->cap * sizeof(Ins)); }
  Ins *i = &c->c[c->n]; i->op = op; i->a = a; i->b = b; i->u.p = p; return c->n++;
}
static void sk(Chunk *c, int d){ c->cur += d; if(c->cur > c->maxstk) c->maxstk = c->cur; }
static void lp_push(int **v, int *n, int *cap, int x){ if(*n == *cap){ *cap = *cap ? *cap * 2 : 8; *v = xr(*v, *cap * sizeof(int)); } (*v)[(*n)++] = x; }
static void patch(Chunk *c, int ref, int target){ Ins *i = &c->c[ref >> 1]; if(ref & 1) i->b = target; else i->a = target; }
static void loop_end(Chunk *c, Loop *l, int brk, int cnt){
  for(int i = 0; i < l->nb; i++) patch(c, l->bp[i], brk);
  for(int i = 0; i < l->nc; i++) patch(c, l->cp[i], cnt);
  free(l->bp); free(l->cp);
}
static IC *ic_new(const char *name, Node *n){
  IC *ic = calloc(1, sizeof *ic); ic->name = name; ic->n = n;
  if(n){ const char *s = n->s; ic->kind = !strcmp(s, "true") ? 1 : !strcmp(s, "false") ? 2 : (!strcmp(s, "null") || !strcmp(s, "undefined")) ? 3 : 0; }
  return ic;
}
/* variable found through the scope chain, using the inline cache while nothing was declared/removed since */
static inline Val *ic_find(IC *ic, Scope *sc, Dict **dd, int *ix){
  if(ic->sc == sc && ic->ep == g_epoch){ *dd = ic->d; *ix = ic->idx; return &ic->d->v[ic->idx]; }
  Val *p = slookup(sc, ic->name, dd, ix);
  if(p){ ic->sc = sc; ic->d = *dd; ic->idx = *ix; ic->ep = g_epoch; }
  return p;
}
/* variable of the CURRENT scope only (Var declares, For sets its counter there) */
static inline int ic_local(IC *ic, Scope *sc){
  if(ic->sc == sc && ic->ep == g_epoch && ic->d == sc->v) return ic->idx;
  int i = dfind(sc->v, ic->name);
  if(i >= 0){ ic->sc = sc; ic->d = sc->v; ic->ep = g_epoch; ic->idx = i; }
  return i;
}

/* compile() may raise a Log error (invalid expression): catch it and return NULL so the statement is left to the tree path */
static Node *cg_try_compile(const char *e){
  jmp_buf jb, *old = T->jb; Node *volatile r = NULL; T->jb = &jb;
  if(!setjmp(jb)) r = compile(e);
  T->jb = old; return r;
}

static void cg_expr(Chunk *c, Node *n){
  switch(n->k){
  case 'n': { int i = emit(c, OP_NUM, 0, 0, NULL); c->c[i].u.d = n->n; sk(c, 1); return; }
  case 's': emit(c, OP_STR, 0, 0, n->s); sk(c, 1); return;
  case 'i': emit(c, OP_LOAD, 0, 0, ic_new(n->s, n)); sk(c, 1); return;
  case 'u': cg_expr(c, n->a); emit(c, OP_UN, n->op, 0, NULL); return;
  case 'B': {
    int op = n->op;
    if(op == O_AND || op == O_OR || op == O_NC){
      cg_expr(c, n->a); int j = emit(c, op == O_AND ? OP_JAND : op == O_OR ? OP_JOR : OP_JNC, 0, 0, NULL); sk(c, -1);
      cg_expr(c, n->b); c->c[j].a = c->n; return;
    }
    cg_expr(c, n->a); cg_expr(c, n->b); emit(c, OP_BIN, op, 0, NULL); sk(c, -1); return;
  }
  case '?': {
    cg_expr(c, n->a); int jf = emit(c, OP_JFP, 0, 0, NULL); sk(c, -1);
    cg_expr(c, n->b); int je = emit(c, OP_JMP, 0, 0, NULL); sk(c, -1);
    c->c[jf].a = c->n; cg_expr(c, n->c); c->c[je].a = c->n; return;
  }
  case '.': cg_expr(c, n->a); emit(c, OP_MEMBER, !strcmp(n->s, "length"), 0, n->s); return;
  case '[': cg_expr(c, n->a); cg_expr(c, n->b); emit(c, OP_INDEX, 0, 0, NULL); sk(c, -1); return;
  default: emit(c, OP_TREE, 0, 0, n); sk(c, 1); return;   /* calls, list literals...: evaluated by the tree evaluator */
  }
}

/* the value of Var/Set/Return, as valof() computes it; returns 0 when this form is not handled here ("Text;" needs fm()) */
static int cg_value(Stmt *x, const char **e){
  if(og(x, "text")) return 0;
  const char *t = og(x, "value"); if(t){ *e = t; return 1; }
  *e = x->a.n ? x->a.v[0] : NULL; return 1;
}
/* compile the value expression (or Undefined) so that it leaves exactly one value on the stack; 0 = could not */
static int cg_val(Chunk *c, const char *e){
  if(!e){ emit(c, OP_UND, 0, 0, NULL); sk(c, 1); return 1; }
  Node *nd = cg_try_compile(e); if(!nd) return 0;
  cg_expr(c, nd); return 1;
}

static void cg_list(Chunk *c, SL *l, Loop *lp);
static void cg_fallback(Chunk *c, Stmt *x, Loop *lp){
  int i = emit(c, OP_STMT, -1, -1, x);
  if(lp){ lp_push(&lp->bp, &lp->nb, &lp->cb, i * 2); lp_push(&lp->cp, &lp->nc, &lp->cc, i * 2 + 1); }
}
static void cg_stmt(Chunk *c, Stmt *x, Loop *lp){
  int mark = c->n, mk = c->cur;
  const char *e;
  switch(x->kw){
  case K_set: case K_var: {
    int var = x->kw == K_var;
    if(x->bad || x->h.n < 2 || og(x, "index") || og(x, "key") || (var && (og(x, "list") || og(x, "size") || og(x, "dict")))) break;
    if(!cg_value(x, &e)) break;
    const char *name = x->h.v[x->h.n - 1];
    emit(c, OP_PRE, 0, 0, x);
    if(!var) emit(c, OP_SETCHK, 0, 0, ic_new(name, NULL));   /* Set: "Undeclared variable" is reported before the value is evaluated */
    if(!cg_val(c, e)){ c->n = mark; c->cur = mk; break; }
    if(var) emit(c, OP_VARD, x->h.n > 2 ? typidx(x->h.v[1]) : -1, 0, ic_new(name, NULL));
    else emit(c, OP_SETV, 0, 0, ic_new(name, NULL));
    sk(c, -1); return;
  }
  case K_if: {
    if(x->bad || x->a.n < 1) break;
    Node *nd = cg_try_compile(x->a.v[0]); if(!nd) break;
    emit(c, OP_PRE, 0, 0, x); cg_expr(c, nd); int jf = emit(c, OP_JF, 0, 0, NULL); sk(c, -1);
    cg_list(c, &x->body, lp);
    if(x->alt.n){ int je = emit(c, OP_JMP, 0, 0, NULL); c->c[jf].a = c->n; cg_list(c, &x->alt, lp); c->c[je].a = c->n; }
    else c->c[jf].a = c->n;
    return;
  }
  case K_while: {
    if(x->bad || x->a.n < 1) break;
    Node *nd = cg_try_compile(x->a.v[0]); if(!nd) break;
    Loop L = {0}; L.up = lp;
    emit(c, OP_PRE, 0, 0, x);
    int top = emit(c, OP_LINE, 0, 0, x); cg_expr(c, nd); int jf = emit(c, OP_JF, 0, 0, NULL); sk(c, -1);
    cg_list(c, &x->body, &L);
    int j = emit(c, OP_JMP, top, 0, NULL); (void)j;
    c->c[jf].a = c->n; loop_end(c, &L, c->n, top); return;
  }
  case K_repeat: {
    if(x->bad || x->a.n < 1) break;
    Node *nd = cg_try_compile(x->a.v[0]); if(!nd) break;
    int r = c->nreg++; Loop L = {0}; L.up = lp;
    emit(c, OP_PRE, 0, 0, x); cg_expr(c, nd); emit(c, OP_REPINIT, r, 0, NULL); sk(c, -1);
    int top = emit(c, OP_REPTEST, r, 0, NULL);
    cg_list(c, &x->body, &L);
    int cnt = emit(c, OP_REPSTEP, r, 0, NULL); emit(c, OP_JMP, top, 0, NULL);
    c->c[top].b = c->n; loop_end(c, &L, c->n, cnt); return;
  }
  case K_for: {
    if(x->bad || x->a.n < 2) break;
    Node *n0 = cg_try_compile(x->a.v[0]), *n1 = n0 ? cg_try_compile(x->a.v[1]) : NULL, *n2 = NULL;
    if(!n0 || !n1) break;
    if(x->a.n > 2){ n2 = cg_try_compile(x->a.v[2]); if(!n2) break; }
    int r = c->nreg++; Loop L = {0}; L.up = lp;
    emit(c, OP_PRE, 0, 0, x); cg_expr(c, n0); cg_expr(c, n1);
    if(n2) cg_expr(c, n2); else { int i = emit(c, OP_NUM, 0, 0, NULL); c->c[i].u.d = 1; sk(c, 1); }
    emit(c, OP_FORINIT, r, 0, NULL); sk(c, -3);
    int top = emit(c, OP_FORTEST, r, 0, NULL);
    emit(c, OP_FORSET, r, 0, ic_new(hw_(x, 1), NULL));
    cg_list(c, &x->body, &L);
    int cnt = emit(c, OP_FORSTEP, r, 0, NULL); emit(c, OP_JMP, top, 0, NULL);
    c->c[top].b = c->n; loop_end(c, &L, c->n, cnt); return;
  }
  case K_break: case K_continue: {
    emit(c, OP_PRE, 0, 0, x);
    if(!lp){ emit(c, OP_RET, x->kw == K_break ? ST_BRK : ST_CNT, 0, NULL); return; }
    int j = emit(c, OP_JMP, -1, 0, NULL);
    if(x->kw == K_break) lp_push(&lp->bp, &lp->nb, &lp->cb, j * 2); else lp_push(&lp->cp, &lp->nc, &lp->cc, j * 2);
    return;
  }
  case K_return: {
    if(x->bad) break;
    if(x->q.n){ if(!cg_value(x, &e)) break; } else e = NULL;
    emit(c, OP_PRE, 0, 0, x);
    if(!cg_val(c, e)){ c->n = mark; c->cur = mk; break; }
    emit(c, OP_RETV, 0, 0, NULL); sk(c, -1); return;
  }
  default: break;
  }
  cg_fallback(c, x, lp);
}
static void cg_list(Chunk *c, SL *l, Loop *lp){ for(int i = 0; i < l->n; i++) cg_stmt(c, l->v[i], lp); }
static Chunk *bc_compile(SL *ns){
  Chunk *c = calloc(1, sizeof *c); cg_list(c, ns, NULL); emit(c, OP_RET, ST_OK, 0, NULL); c->maxstk += 4; return c;
}

#define VM_PRE(xx) do { \
    if(IRQ.any && IRQ.on) irq_deliver(); \
    if(chk_stop()){ st = ST_STOP; goto done; } \
    if((nthreads || gil_want) && ((++T->tick) & 127) == 0){ if(S.win.on) present_maybe(); gil_yield(); } \
    T->cur = sc; cur = (xx); } while(0)

/* "l.N: " in front of an error raised by statement x, unless an inner statement already did it (kept out of vm_run so its stack frame stays small: Log recursion nests C frames) */
static __attribute__((noinline)) void vm_err_prefix(Stmt *x){
  const char *e = T->err; int pref = 0;
  if(e[0] == 'l' && e[1] == '.'){ const char *q = e + 2; while(isdigit((unsigned char)*q)) q++; pref = q > e + 2 && *q == ':'; }
  if(!pref){ char t[1024]; snprintf(t, sizeof t, "l.%d: %s", x->n, e); strncpy(T->err, t, sizeof T->err - 1); T->err[sizeof T->err - 1] = 0; }
}
static int vm_run(Chunk *c, Scope *sc){
  Val stk[c->maxstk + 1]; double regs[c->nreg * 3 + 1];
  __asm__ volatile("" : : "r"(stk), "r"(regs) : "memory");   /* the stack is read again after a longjmp: make the compiler treat it as shared memory */
  Val *sp = stk; volatile long spsave = 0; Stmt *volatile cur = NULL; int st = ST_OK;
  jmp_buf jb, *old = T->jb; T->jb = &jb;
  if(setjmp(jb)){
    T->jb = old;
    for(long i = 0; i < spsave; i++) vdrop(stk[i]);   /* values still on the VM stack when the error was raised */
    if(cur) vm_err_prefix(cur);
    longjmp(*old, 1);
  }
  const Ins *code = c->c; const Ins *pc = code;
  for(;;){
    const Ins *in = pc++;
    switch(in->op){
    case OP_STMT: {
      Stmt *x = in->u.p; VM_PRE(x); spsave = 0;
      st = one(x, sc);
      if(st == ST_OK) break;
      if(st == ST_BRK && in->a >= 0){ st = ST_OK; pc = code + in->a; break; }
      if(st == ST_CNT && in->b >= 0){ st = ST_OK; pc = code + in->b; break; }
      goto done;
    }
    case OP_PRE: { Stmt *x = in->u.p; VM_PRE(x); spsave = 0; break; }
    case OP_LINE: cur = in->u.p; T->cur = sc; break;
    case OP_NUM: sp->t = T_NUM; sp->u.n = in->u.d; sp++; break;
    case OP_STR: *sp = Vs(in->u.p); sp++; break;
    case OP_UND: *sp++ = Vu(); break;
    case OP_LOAD: {
      IC *ic = in->u.p; Dict *d; int ix; Val *p = ic_find(ic, sc, &d, &ix);
      if(p){ *sp = vref(*p); sp++; break; }
      if(ic->kind){ *sp++ = ic->kind == 1 ? Vb(1) : ic->kind == 2 ? Vb(0) : Vu(); break; }
      spsave = sp - stk; *sp = eval(ic->n, sc); sp++; break;   /* t, Math, Infinity, NaN, Math members or "Undeclared variable" */
    }
    case OP_UN: {
      Val v = sp[-1]; int op = in->a; Val r; spsave = sp - stk;
      if(op == '!') r = Vb(!truthy(v));
      else if(op == '~') r = Vn((double)i32v(~toint(v)));
      else { if(!isnumv(v)) lerr("Invalid operand for %c", op); r = Vn(op == '-' ? -v.u.n : v.u.n); }
      vdrop(v); sp[-1] = r; break;
    }
    case OP_BIN: {
      Val *b = sp - 1, *a = sp - 2;
      if(a->t == T_NUM && b->t == T_NUM){
        double x = a->u.n, y = b->u.n; int h = 1;
        switch(in->a){
        case O_ADD: a->u.n = x + y; break; case O_SUB: a->u.n = x - y; break; case O_MUL: a->u.n = x * y; break; case O_DIV: a->u.n = x / y; break;
        case O_LT: *a = Vb(x < y); break; case O_GT: *a = Vb(x > y); break; case O_LE: *a = Vb(x <= y); break; case O_GE: *a = Vb(x >= y); break;
        case O_EQ: case O_SEQ: *a = Vb(x == y); break; case O_NE: case O_SNE: *a = Vb(x != y); break;
        default: h = 0;
        }
        if(h){ sp--; break; }
      }
      spsave = sp - stk; Val r = binop(in->a, *a, *b); vdrop(*a); vdrop(*b); *a = r; sp--; break;
    }
    case OP_JF: { Val v = *--sp; int t = truthy(v); vdrop(v); if(!t) pc = code + in->a; break; }
    case OP_JFP: { Val v = *--sp; int t = truthy(v); vdrop(v); if(!t) pc = code + in->a; break; }
    case OP_JMP: pc = code + in->a; break;
    case OP_JAND: if(!truthy(sp[-1])) pc = code + in->a; else { vdrop(sp[-1]); sp--; } break;
    case OP_JOR: if(truthy(sp[-1])) pc = code + in->a; else { vdrop(sp[-1]); sp--; } break;
    case OP_JNC: if(sp[-1].t != T_UND) pc = code + in->a; else { vdrop(sp[-1]); sp--; } break;
    case OP_MEMBER: {
      Val o = sp[-1], r = Vu(); const char *nm = in->u.p;
      if(in->a && (o.t == T_LIST || o.t == T_STR)) r = Vn(o.t == T_LIST ? LP(o)->n : SP(o)->len);
      else if(o.t == T_DICT){ Val *p = dget(DP(o), nm); if(p) r = vref(*p); }
      vdrop(o); sp[-1] = r; break;
    }
    case OP_INDEX: {
      Val o = sp[-2], i = sp[-1], r = Vu();
      if(o.t == T_DICT){ char *k = jstr(i); Val *p = dget(DP(o), k); if(p) r = vref(*p); free(k); }
      else if(o.t == T_LIST || o.t == T_STR){
        ll ix = toint(i); int len = o.t == T_LIST ? LP(o)->n : SP(o)->len;
        if(ix >= 0 && ix < len) r = o.t == T_LIST ? vref(LP(o)->a[ix]) : Vsn(CSTR(o) + ix, 1);
      }
      vdrop(o); vdrop(i); sp--; sp[-1] = r; break;
    }
    case OP_TREE: spsave = sp - stk; *sp = eval((Node *)in->u.p, sc); sp++; break;
    case OP_SETCHK: { IC *ic = in->u.p; Dict *d; int ix; spsave = 0; if(!ic_find(ic, sc, &d, &ix)) lerr("Undeclared variable: %s", ic->name); break; }
    case OP_SETV: {
      IC *ic = in->u.p; Dict *d; int ix; spsave = sp - stk;
      if(!ic_find(ic, sc, &d, &ix)) lerr("Undeclared variable: %s", ic->name);
      Val nv = cv(d->ty[ix], sp[-1]); sp--; vdrop(d->v[ix]); d->v[ix] = nv; break;
    }
    case OP_VARD: {
      IC *ic = in->u.p; int ty = in->a; spsave = sp - stk;
      Val nv = cv(ty, sp[-1]); sp--;
      int i = ic_local(ic, sc);
      if(i >= 0){ vdrop(sc->v->v[i]); sc->v->v[i] = nv; sc->v->ty[i] = ty; }
      else { i = dset(sc->v, ic->name, nv); sc->v->ty[i] = ty; }
      break;
    }
    case OP_RET: st = in->a; goto done;
    case OP_RETV: vdrop(T->retv); T->retv = *--sp; st = ST_RET; goto done;
    case OP_FORINIT: {
      double stp = tonum(sp[-1]), b = tonum(sp[-2]), a = tonum(sp[-3]);
      vdrop(sp[-1]); vdrop(sp[-2]); vdrop(sp[-3]); sp -= 3; spsave = 0;
      if(stp == 0) lerr("The For step cannot be 0");
      regs[in->a * 3] = a; regs[in->a * 3 + 1] = b; regs[in->a * 3 + 2] = stp; break;
    }
    case OP_FORTEST: { double *r = &regs[in->a * 3]; if(!(r[2] > 0 ? r[0] < r[1] : r[0] > r[1])) pc = code + in->b; break; }
    case OP_FORSET: {
      IC *ic = in->u.p; double i = regs[in->a * 3]; int ix = ic_local(ic, sc);
      if(ix >= 0){ vdrop(sc->v->v[ix]); sc->v->v[ix] = Vn(i); } else dset(sc->v, ic->name, Vn(i));
      break;
    }
    case OP_FORSTEP: regs[in->a * 3] += regs[in->a * 3 + 2]; break;
    case OP_REPINIT: { ll n = dint(tonum(sp[-1])); vdrop(sp[-1]); sp--; regs[in->a * 3] = 0; regs[in->a * 3 + 1] = (double)n; break; }
    case OP_REPTEST: if(!(regs[in->a * 3] < regs[in->a * 3 + 1])) pc = code + in->b; break;
    case OP_REPSTEP: regs[in->a * 3] += 1; break;
    }
  }
done:
  T->jb = old; return st;
}

static int ex_tree(SL *ns, Scope *sc){
  for(int i = 0; i < ns->n; i++){
    Stmt *x = ns->v[i];
    if(IRQ.any && IRQ.on) irq_deliver();
    if(chk_stop()) return ST_STOP;
    if((nthreads || gil_want) && ((++T->tick) & 127) == 0){ if(S.win.on) present_maybe(); gil_yield(); }
    T->cur = sc;
    jmp_buf jb, *old = T->jb; T->jb = &jb; int st;
    if(!setjmp(jb)){ st = one(x, sc); T->jb = old; }
    else {
      T->jb = old; const char *e = T->err; int pref = 0;
      if(e[0] == 'l' && e[1] == '.'){ const char *q = e + 2; while(isdigit((unsigned char)*q)) q++; pref = q > e + 2 && *q == ':'; }
      if(!pref){ char t[1024]; snprintf(t, sizeof t, "l.%d: %s", x->n, e); strncpy(T->err, t, sizeof T->err - 1); T->err[sizeof T->err - 1] = 0; }
      longjmp(*old, 1);
    }
    if(st) return st;
  }
  return ST_OK;
}
static int ex(SL *ns, Scope *sc){
  if(!g_bc) return ex_tree(ns, sc);
  if(!ns->n) return ST_OK;
  if(!ns->bc) ns->bc = bc_compile(ns);
  return vm_run(ns->bc, sc);
}
static int sleep_stmt(double ms){ return sleep_ms(ms, 0); }

static int one(Stmt *x, Scope *sc){
  int k = x->kw; SV *h = &x->h; T->cur = sc;
  switch(k){
  case K_use:
    if(x->q.n){
      char *j = pjoin(S.path, x->q.v[0]), *f = normpath(j); free(j);
      const char *fr0 = "host"; if(x->q.n > 1){ char *sc2 = strchr(x->q.v[1], ';'); if(sc2 && sc2[1]) fr0 = sc2 + 1; }
      char *fr = lowerdup(fr0); SL *nodes = load(f, fr); Scope *top = stop_(sc);
      reg_defs(nodes, top, top); char *p0 = S.path; S.path = pdirname(f);
      int st = ex(nodes, sc); S.path = p0; return st;
    } else return use_lib(sc, h->n > 1 ? h->v[1] : "");
    break;
  case K_print: { char *s = fm(x->q.n ? x->q.v[0] : ""); out(s); free(s); break; }
  case K_serial: { const char *q = x->q.n ? x->q.v[0] : ""; if(!strncasecmp(q, "write;", 6)) q += 6; char *s = fm(q); out(s); free(s); break; }
  case K_sound: {
    const char *fq = NULL, *ms = NULL;
    for(int i = 0; i < x->no; i++){ if(!strcasecmp(x->o[i].v[0], "freq") && x->o[i].n > 1) fq = x->o[i].v[1]; if(!strcasecmp(x->o[i].v[0], "ms") && x->o[i].n > 1) ms = x->o[i].v[1]; }
    Val f = ev(fq ? fq : "440"), m = ev(ms ? ms : "200"); char *a = jstr(f), *b = jstr(m);
    if(S.win.on) win_sound(tonum(f), tonum(m)); else { char t[256]; snprintf(t, sizeof t, "\a[sound %s Hz, %s ms]", a, b); out(t); }
    double d = tonum(m); free(a); free(b); vdrop(f); vdrop(m); if(sleep_stmt(d)) return ST_STOP; break;
  }
  case K_var: case K_set: do_vs(x, k, sc); break;
  case K_push: case K_pop: case K_remove: case K_insert: case K_sort: case K_shuffle: do_lst(x, k, sc); break;
  case K_split: do_split(x, sc); break;
  case K_each: {
    Val a = ev(arg(x, 0)); if(a.t != T_LIST){ vdrop(a); lerr("Each needs a list"); }
    List *l = LP(a); int n = l->n; Val *cp = xm((n + 1) * sizeof(Val)); for(int i = 0; i < n; i++) cp[i] = vref(l->a[i]);
    int r = 0;
    for(int i = 0; i < n && !r; i++){ dset(sc->v, hw_(x, 1), vref(cp[i])); r = lp(&x->body, sc); }
    for(int i = 0; i < n; i++) vdrop(cp[i]); free(cp); vdrop(a); if(r > 0) return r; break;
  }
  case K_def: fn_set(stop_(sc), h->v[1], x, stop_(sc)); break;
  case K_call: return docall(x, sc);
  case K_return: vdrop(T->retv); T->retv = x->q.n ? valof(x) : Vu(); return ST_RET;
  case K_if: {
    Val c = ev(arg(x, 0)); int t = truthy(c); vdrop(c); T->cur = sc;
    if(t) return ex(&x->body, sc); else if(x->alt.n) return ex(&x->alt, sc); break;
  }
  case K_switch: {
    Val v = ev(arg(x, 0)); Stmt *hit = NULL, *dflt = NULL; T->cur = sc;
    for(int i = 0; i < x->body.n && !hit; i++){
      Stmt *c = x->body.v[i];
      if(c->kw == K_default){ dflt = c; continue; }
      if(c->kw != K_case) lerr("Only Case(...) and Default are allowed directly inside a Switch");
      for(int j = 0; j < c->a.n && !hit; j++){ Val w = ev(c->a.v[j]); int eq = veq(v, w); vdrop(w); if(eq) hit = c; }
    }
    vdrop(v); T->cur = sc;
    if(!hit) hit = dflt;
    if(hit) return ex(&hit->body, sc);
    break;
  }
  case K_case: case K_default: lerr("%s is only valid directly inside a Switch", h->v[0]);
  case K_while:
    for(;;){ T->cur = sc; Val c = ev(arg(x, 0)); int t = truthy(c); vdrop(c); if(!t) break; int r = lp(&x->body, sc); if(r < 0) break; if(r > 0) return r; }
    break;
  case K_repeat: { ll n = evi(arg(x, 0)); for(ll i = 0; i < n; i++){ int r = lp(&x->body, sc); if(r < 0) break; if(r > 0) return r; } break; }
  case K_for: {
    double a = evd(arg(x, 0)), b = evd(arg(x, 1)), st = x->a.n > 2 ? evd(x->a.v[2]) : 1;
    if(st == 0) lerr("The For step cannot be 0");
    for(double i = a; st > 0 ? i < b : i > b; i += st){ dset(sc->v, hw_(x, 1), Vn(i)); int r = lp(&x->body, sc); if(r < 0) break; if(r > 0) return r; }
    break;
  }
  case K_break: return ST_BRK;
  case K_continue: return ST_CNT;
  case K_setup: return ex(&x->body, sc);
  case K_loop:
    while(!S.stop){ int r = lp(&x->body, sc); if(r < 0) break; if(r > 0) return r; if(sleep_stmt(1)) return ST_STOP; }
    break;
  case K_wait: {
    if(!x->no || x->o[0].n < 1) lerr("Wait: missing option");
    SV *o0 = &x->o[0]; const char *m = o0->v[0];
    if(!strcasecmp(m, "press")){ outn("[Press Enter to continue] "); char *l = readline_nogil(); if(!l) lerr("End of input (EOF)"); free(l); }
    else if(!strcasecmp(m, "until")){
      Buf c = {0}; for(int i = 1; i < o0->n; i++){ if(i > 1) bc(&c, ';'); bs(&c, o0->v[i]); }
      char *cs = btake(&c);
      for(;;){ T->cur = sc; Val v = ev(cs); int t = truthy(v); vdrop(v); if(t) break; if(sleep_stmt(10)){ free(cs); return ST_STOP; } }
      free(cs);
    } else {
      if(o0->n < 2) lerr("Wait: missing value");
      double v = evd(o0->v[1]); if(!strcasecmp(m, "s") || !strcasecmp(m, "sec")) v *= 1000; else if(!strcasecmp(m, "us")) v /= 1000;
      if(sleep_stmt(v)) return ST_STOP;
    }
    break;
  }
  case K_try: {
    jmp_buf jb, *old = T->jb; volatile int depth = T->depth; char *volatile p0 = S.path; Scope *volatile vsc = sc; T->jb = &jb;
    if(!setjmp(jb)){ int st = ex(&x->body, sc); T->jb = old; return st; }
    sc = vsc; T->jb = old; T->depth = depth; S.path = p0; T->cur = sc;
    if(x->cv && *x->cv){
      const char *e = T->err; if(e[0] == 'l' && e[1] == '.'){ const char *q = e + 2; while(isdigit((unsigned char)*q)) q++; if(q > e + 2 && q[0] == ':' && q[1] == ' ') e = q + 2; }
      dset(sc->v, x->cv, Vs(e));
    }
    return ex(&x->cat, sc);
  }
  case K_assert: {
    const char *c = og(x, "cond"); if(!c) lerr("Assert needs Cond");
    Val v = ev(c); int t = truthy(v); vdrop(v);
    if(!t){ const char *tx = og(x, "text"); char *m = fm(tx && *tx ? tx : c); char buf[600]; snprintf(buf, sizeof buf, "%s", m); free(m); lerr("Assert failed: %s", buf); }
    break;
  }
  case K_yield: gil_yield(); break;
  case K_stop: if(stop_(sc)->xd) return ST_RET; S.stop = 1; return ST_STOP;
  case K_panic: {
    const char *q = x->q.n ? x->q.v[0] : "no message"; if(!strncasecmp(q, "text;", 5)) q += 5;
    char *m = fm(q); fprintf(stderr, "*** KERNEL PANIC: %s ***\n", m); char b[600]; snprintf(b, sizeof b, "%s", m); free(m); lerr("KERNEL PANIC: %s", b);
  }
  case K_input: {
    const char *n = hw_(x, 1); if(!shas(sc, n)) lerr("Undeclared variable: %s (declare it first with Var)", n);
    const char *pq0 = x->q.n ? x->q.v[0] : ""; if(!strncasecmp(pq0, "prompt;", 7)) pq0 += 7; char *pq = fm(pq0);
    const char *dflt = og(x, "default"), *lo = og(x, "min"), *hi = og(x, "max");
    for(;;){
      if(*pq){ outn(pq); outn(" "); } else outn("> ");
      char *r = readline_nogil(); if(!r){ free(pq); lerr("End of input (EOF)"); }
      char *t = strip_dup(r); if(!*t && dflt){ Val d = ev(dflt); free(r); r = jstr(d); vdrop(d); } free(t);
      Val cur = sget(sc, n); int isstr = sty(sc, n) == 6 || cur.t == T_STR; vdrop(cur);
      if(isstr){ ssetv(sc, n, Vs(r)); free(r); break; }
      char *e; double v = strtod(r, &e); int ok = *r && !*e; free(r);
      if(!ok){ out("Enter a number"); continue; }
      if(lo && v < evd(lo)){ Val m = ev(lo); char *ms = jstr(m); char t[128]; snprintf(t, sizeof t, "The minimum is %s", ms); out(t); free(ms); vdrop(m); continue; }
      if(hi && v > evd(hi)){ Val m = ev(hi); char *ms = jstr(m); char t[128]; snprintf(t, sizeof t, "The maximum is %s", ms); out(t); free(ms); vdrop(m); continue; }
      ssetv(sc, n, Vn(v)); break;
    }
    free(pq); break;
  }
  case K_g3d: case K_graphics3d: do_g3d(x); break;
  case K_ui: do_ui(x, sc); break;
  case K_dyn2d: do_dyn(x); break;
  case K_ram: do_ram(x); break;
  case K_cpu: do_cpu(x); break;
  case K_irq: do_irq(x); break;
  case K_pci: do_pci(x); break;
  case K_dev: do_dev(x); break;
  case K_admin: do_admin(x); break;
  case K_console: do_console(x, sc); break;
  case K_sys: {
    into_need(x); Val d = Vd(); Dict *D = DP(d);
    dset(D, "ghz", Vn(3)); dset(D, "cpu", Vs("Log-SoC 3.0 GHz")); dset(D, "ram_mb", Vn(4096)); dset(D, "mem_bytes", Vn((double)S.memsz));
    dset(D, "width", Vn(S.fb ? S.fb->w : 0)); dset(D, "height", Vn(S.fb ? S.fb->h : 0)); dset(D, "kernel", Vn(0));
    dset(D, "uptime_ms", Vn((double)(long)((now() - S.t0) * 1000)));
    int nt = 0; for(int i = 0; i < S.ntasks; i++) nt += S.tasks[i]->on; dset(D, "tasks", Vn(nt)); dset(D, "version", Vs("1.0-c"));
    sys_host(D);
    dset(D, "pid", Vn(getpid())); dset(D, "hw", Vb(S.hw)); dset(D, "allow_disk", Vb(S.allow_disk)); dset(D, "allow_pins", Vb(S.allow_pins)); dset(D, "allow_net", Vb(S.allow_net));
    into(x, d); break;
  }
  case K_mem: do_mem(x); break;
  case K_disk: do_disk(x); break;
  case K_host: do_host(x); break;
  case K_os: do_os(x); break;
  case K_lib: do_lib(x); break;
  case K_i2c: do_i2c(x); break;
  case K_spi: do_spi(x); break;
  case K_uart: do_uart(x); break;
  case K_watchdog: do_watchdog(x); break;
  case K_net: do_net(x); break;
  case K_http: do_http(x); break;
  case K_mqtt: do_mqtt(x); break;
  case K_store: {
    const char *w = hw_(x, 1); const char *ko = og(x, "key"); Buf kb = {0}; bs(&kb, "logdata:"); bs(&kb, ko ? ko : ""); char *key = btake(&kb);
    int err; size_t n; char *tx = readfile(S.stpath, &n); Val d = tx ? jparse(tx, &err) : Vu(); if(!tx || err || d.t != T_DICT){ vdrop(d); d = Vd(); } free(tx);
    if(!strcasecmp(w, "save")){
      const char *vs_ = og(x, "value"); dset(DP(d), key, ev(vs_ ? vs_ : "undefined"));
      Buf b = {0}; jdump(&b, d); char *s = btake(&b); writefile(S.stpath, s, b.n, "wb"); free(s);
    } else if(!strcasecmp(w, "load")){
      const char *to = og(x, "into"), *df = og(x, "default"); if(!to || !shas(sc, to)) lerr("Undeclared variable: %s", to ? to : "(null)");
      Val *p = dget(DP(d), key); Val v = p ? vref(*p) : (df ? ev(df) : sget(sc, to)); ssetv(sc, to, v);
    } else lerr("Store: use Save or Load");
    vdrop(d); free(key); break;
  }
  case K_import: do_import(x, sc); break;
  case K_screen: case K_display: do_scr(x); break;
  case K_reg: {
    const char *w = NULL; static const char *HW[] = {"map","unmap","read","write","set","clear","toggle",NULL};
    for(int i = 1; i < h->n && !w; i++) for(int j = 0; HW[j]; j++) if(!strcasecmp(h->v[i], HW[j])){ w = HW[j]; break; }
    if(w) do_reg(x, w); else do_scr(x); break;
  }
  case K_port: do_port(x, hw_(x, 1)[0] ? (!strcasecmp(hw_(x, 1), "in") ? "in" : !strcasecmp(hw_(x, 1), "out") ? "out" : "?") : "?"); break;
  case K_expect: {
    if(!S.fb) lerr("Screen not initialized");
    ll ax = evi(arg(x, 0)), ay = evi(arg(x, 1)); Col d = fb_get(S.fb, ax, ay); ll R = -1, G = -1, B = -1;
    if(x->no) for(int i = 0; i < x->o[0].n; i++){ char *eq = strchr(x->o[0].v[i], '='); if(!eq) continue; char kk = toupper((unsigned char)x->o[0].v[i][0]); ll v = evi(eq + 1); if(kk == 'R') R = v; else if(kk == 'G') G = v; else if(kk == 'B') B = v; }
    if(d.r != R || d.g != G || d.b != B){
      const char *m = "EXPECT"; char mm[256] = ""; if(x->els){ const char *a = strchr(x->els, '"'); if(a){ const char *b = strchr(a + 1, '"'); if(b){ snprintf(mm, sizeof mm, "%.*s", (int)(b - a - 1), a + 1); m = mm; } } }
      lerr("HALT %s: pixel (%lld,%lld) expected (%lld, %lld, %lld) but read (%d, %d, %d)", m, ax, ay, R, G, B, d.r, d.g, d.b);
    }
    char t[128]; snprintf(t, sizeof t, "Expect OK: pixel (%lld,%lld) verified", ax, ay); out(t); break;
  }
  case K_task:
    if(h->n < 2) lerr("Task needs a name: Task:enemy{ ... }");
    if(!x->has_body) lerr("Task needs a { } block");
    start_task(h->v[1], &x->body, scope_new(sc), 0, -1); break;
  case K_spawn: {
    Fn *f; const char *nm = hw_(x, 1); char full[256];
    if(h->n > 2){ Mod *m = mod_alias(h->v[1]); if(!m) lerr("Module not imported: %s", h->v[1]); f = fn_get(stop_(m->sc), h->v[2]); snprintf(full, sizeof full, "%s:%s", h->v[1], h->v[2]); nm = full; if(!f) lerr("Function not defined in module %s: %s", h->v[1], h->v[2]); }
    else { f = fn_get(stop_(sc), h->v[1]); if(!f) lerr("Function not defined: %s", h->v[1]); }
    if(x->a.n != f->x->a.n) lerr("%s espera %d argumento(s) y recibio %d", nm, f->x->a.n, x->a.n);
    Scope *loc = scope_new(f->sc); for(int i = 0; i < x->a.n; i++) sdecl(loc, f->x->a.v[i], ev(x->a.v[i]), -1);
    S.tid++; const char *io = og(x, "id"); char *id = io ? fm(io) : xs("");
    char dn[300]; if(!*id) snprintf(dn, sizeof dn, "%s#%d", h->v[1], S.tid); start_task(*id ? id : dn, &f->x->body, loc, 0, -1); free(id); break;
  }
  case K_kill: {
    char *nm = h->n > 1 ? xs(h->v[1]) : fm(og(x, "id") ? og(x, "id") : "");
    if(!strcasecmp(nm, "all")){ for(int i = 0; i < S.ntasks; i++) S.tasks[i]->stop = 1; }
    else { Task *t = task_find(nm); if(!t) lerr("Unknown task: %s", nm); t->stop = 1; if(t->proc) killproc(t->proc); }
    free(nm); break;
  }
  case K_join: {
    char *nm = h->n > 1 ? xs(h->v[1]) : fm(og(x, "id") ? og(x, "id") : ""); Task *t = task_find(nm); if(!t) lerr("Unknown task: %s", nm); free(nm);
    while(t->on){ if(chk_stop()) return ST_STOP; nap(10000); } break;
  }
  case K_lock: {
    const char *n = hw_(x, 1);
    for(;;){ Val *p = dget(DP(S.locks), n); if(!p || !p->u.n){ dset(DP(S.locks), n, Vn(1)); break; } if(chk_stop()) return ST_STOP; nap(1000); }
    break;
  }
  case K_unlock: dset(DP(S.locks), hw_(x, 1), Vn(0)); break;
  case K_send: { Val *q = dget(DP(S.queues), hw_(x, 1)); if(!q){ dset(DP(S.queues), hw_(x, 1), Vl()); q = dget(DP(S.queues), hw_(x, 1)); } lpush(LP(*q), valof(x)); break; }
  case K_recv: {
    const char *n = hw_(x, 1), *to = og(x, "into"), *okv = og(x, "ok"), *tm = og(x, "timeout");
    double dl = tm ? now() + evd(tm) / 1000 : INFINITY; int got = 0; Val v = Vu();
    for(;;){
      Val *q = dget(DP(S.queues), n);
      if(q && LP(*q)->n){ List *l = LP(*q); v = l->a[0]; memmove(&l->a[0], &l->a[1], (l->n - 1) * sizeof(Val)); l->n--; got = 1; break; }
      if(now() >= dl) break; if(chk_stop()) return ST_STOP; nap(5000);
    }
    T->cur = sc;
    if(got && to){ if(!shas(sc, to)) lerr("Undeclared variable: %s", to); ssetv(sc, to, v); } else vdrop(v);
    if(okv){ if(!shas(sc, okv)) lerr("Undeclared variable: %s", okv); ssetv(sc, okv, Vn(got)); }
    break;
  }
  case K_on: {
    const char *nm = hw_(x, 1);
    if(!strcasecmp(nm, "timer")){ const char *ev_ = og(x, "every"); ll ms = evi(ev_ && *ev_ ? ev_ : "1000"); if(ms < 10) ms = 10; S.tid++; char id[64]; snprintf(id, sizeof id, "timer#%d", S.tid); scope_ref(sc); start_task(id, &x->body, sc, 0, (int)ms); }
    else if(!strcasecmp(nm, "net")){
      /* v2.1: On:Net("Request" | "Connection" | "Data" | "Udp" | "Closed") */
      const char *en = x->no ? x->o[0].v[0] : ""; int ne = -1; char sub[16];
      if(!strcasecmp(en, "request")){ ne = NE_REQUEST; strcpy(sub, "request"); } else if(!strcasecmp(en, "connection")){ ne = NE_CONNECTION; strcpy(sub, "connection"); }
      else if(!strcasecmp(en, "data")){ ne = NE_DATA; strcpy(sub, "data"); } else if(!strcasecmp(en, "udp")){ ne = NE_UDP; strcpy(sub, "udp"); } else if(!strcasecmp(en, "closed")){ ne = NE_CLOSED; strcpy(sub, "closed"); }
      else if(!strcasecmp(en, "wsopen")){ ne = NE_WSOPEN; strcpy(sub, "wsopen"); } else if(!strcasecmp(en, "wsmessage")){ ne = NE_WSMSG; strcpy(sub, "wsmsg"); }
      else if(!strcasecmp(en, "wsclose")){ ne = NE_WSCLOSE; strcpy(sub, "wsclose"); } else if(!strcasecmp(en, "message")){ ne = NE_MESSAGE; strcpy(sub, "message"); }
      else lerr("On:Net: use Request, Connection, Data, Udp, Closed, WsOpen, WsMessage, WsClose or Message");
      net_perm("On:Net"); if(S.nevh >= 64) lerr("Too many event handlers");
      EvH *eh = &S.evh[S.nevh]; memset(eh, 0, sizeof *eh); eh->kind = EV_NET; eh->body = &x->body; eh->sc = sc; snprintf(eh->sub, sizeof eh->sub, "%s", sub);
      scope_ref(sc); S.nevh++; S.npinh++; net_has[ne]++; start_evthread(); net_start();
    }
    else if(!strcasecmp(nm, "pin")){
      /* v2.1: On:Pin(5)("Rising") / ("Falling") / ("Change"): runs the block when the pin changes level */
      ll pn = x->a.n ? evi(x->a.v[0]) : -1; if(pn < 0 || pn >= 64) lerr("On:Pin needs a pin number 0-63, for example On:Pin(5)(\"Rising\")");
      const char *ed = x->no ? x->o[0].v[0] : "Change"; char edl[16];
      if(!strcasecmp(ed, "rising")) strcpy(edl, "rising"); else if(!strcasecmp(ed, "falling")) strcpy(edl, "falling"); else if(!strcasecmp(ed, "change")) strcpy(edl, "change");
      else lerr("On:Pin: use Rising, Falling or Change");
      if(S.nevh >= 64) lerr("Too many event handlers");
      if(S.hw){ int dm = -1; pin_hw((int)pn, "read", NULL, &dm); }   /* permission check + maps the GPIO */
      EvH *eh = &S.evh[S.nevh]; memset(eh, 0, sizeof *eh); eh->kind = EV_PIN; eh->body = &x->body; eh->sc = sc;
      snprintf(eh->id, sizeof eh->id, "%lld", pn); snprintf(eh->sub, sizeof eh->sub, "%s", edl);
      scope_ref(sc); S.nevh++; S.npinh++;
      start_evthread(); if(S.hw){ pinpoll_start(); pinpoll_watch((int)pn); }
      pin_watch[pn]++;
    }
    else {
      const char *a0 = x->no && x->o[0].n == 1 ? x->o[0].v[0] : "";
      int kind; char hid[64] = "";
      if(!strcasecmp(nm, "key")) kind = EV_KEY; else if(!strcasecmp(nm, "mouse")) kind = EV_MOUSE; else if(!strcasecmp(nm, "canvas")) kind = EV_CANVAS;
      else if(!strcasecmp(nm, "start_button")) kind = EV_START; else { kind = EV_UI; snprintf(hid, sizeof hid, "%s", nm); }
      if(S.nevh >= 64) lerr("Too many event handlers");
      EvH *eh = &S.evh[S.nevh]; memset(eh, 0, sizeof *eh); eh->kind = kind; eh->body = &x->body; eh->sc = sc;
      snprintf(eh->id, sizeof eh->id, "%s", hid);
      if(kind == EV_KEY || kind == EV_MOUSE) snprintf(eh->sub, sizeof eh->sub, "%s", a0);
      scope_ref(sc); S.nevh++;
      int w = (kind != EV_KEY || eh->sub[0] || S.win.on) ? win_ensure() : 0;
      if(!w && kind == EV_KEY) start_keys();
    }
    break;
  }
  case K_proc: {
    const char *w = hw_(x, 1); into_need(x);
    if(!strcasecmp(w, "list")){ Val l = Vl(); for(int i = 0; i < S.ntasks; i++) if(S.tasks[i]->on) lpush(LP(l), Vs(S.tasks[i]->name)); into(x, l); }
    else if(!strcasecmp(w, "alive")){ const char *io = og(x, "id"); char *id = fm(io ? io : ""); Task *t = task_find(id); free(id); into(x, Vn(t && t->on)); }
    else lerr("Proc: use List or Alive");
    break;
  }
  case K_pin: {
    ll n = h->n > 1 ? atoll(h->v[1]) : -1; if(n < 0 || n >= 64) lerr("Pin out of range (0-63)");
    if(!x->no) lerr("Pin: use Mode, Set, Toggle, Read, PWM, Duty, ADC, Analog or Safe");
    char t[96]; int res = -1;
    for(int oi_ = 0; oi_ < x->no; oi_++){   /* v2.1: several options in one statement, e.g. Pin:13("PWM;500","Duty;25") */
      SV *a = &x->o[oi_]; const char *c = a->v[0], *a1 = a->n > 1 ? a->v[1] : "";
      if(!strcasecmp(c, "set")){ int hi = !strcasecmp(a1, "high") || !strcmp(a1, "1"); int old = S.pins[n]; S.pins[n] = hi; if(S.hw) pin_hw((int)n, "set", a1, &res); else if(old != hi && pin_watch[n]) push_edge((int)n, hi); snprintf(t, sizeof t, "[pin %lld] = %d", n, S.pins[n]); out(t); }
      else if(!strcasecmp(c, "toggle")){ int old = S.pins[n]; S.pins[n] ^= 1; if(S.hw) pin_hw((int)n, "toggle", a1, &res); else if(pin_watch[n]) push_edge((int)n, S.pins[n]); (void)old; snprintf(t, sizeof t, "[pin %lld] = %d", n, S.pins[n]); out(t); }
      else if(!strcasecmp(c, "read")){ if(S.hw){ pin_hw((int)n, "read", a1, &res); S.pins[n] = res; } into(x, Vn(pin_level((int)n))); }
      else if(!strcasecmp(c, "mode")){ if(S.hw) pin_hw((int)n, "mode", a1, &res); }
      /* v2.1: Pin:N("Output") / Pin:N("Input[;PullUp|PullDown]") are in the manual (ch. 6) and the simulator accepts them; logl 2.0 rejected them.
       * Pull-up/down is accepted but NOT applied to the real GPIO yet (needs the GPPUD sequence): NOT IMPLEMENTED. */
      else if(!strcasecmp(c, "output")){ if(S.hw) pin_hw((int)n, "mode", "out", &res); }
      else if(!strcasecmp(c, "input")){ if(S.hw) pin_hw((int)n, "mode", "in", &res); }
      else if(!strcasecmp(c, "pwm")){
        double f = evd(a1);
        if(f == 0){ PST[n].pwm = 0; if(S.hw) pwm_hw_stop((int)n); snprintf(t, sizeof t, "[pin %lld] PWM off", n); out(t); }
        else {
          if(f < 1 || f > 100000) lerr("Pin: PWM frequency must be between 1 and 100000 Hz");
          if(S.hw){ need_perm(S.allow_pins, "Pin", "--allow-pins"); if(f > 1000) lerr("Pin: PWM on real pins is software PWM and goes up to 1000 Hz"); }
          PST[n].freq = f; PST[n].pwm = 1;
          if(S.hw){ pin_hw((int)n, "mode", "out", &res); pwm_hw_start((int)n); }
          snprintf(t, sizeof t, "[pin %lld] PWM %g Hz, duty %g%%", n, PST[n].freq, PST[n].duty); out(t);
        }
      }
      else if(!strcasecmp(c, "duty")){
        if(!PST[n].pwm) lerr("Pin: set PWM;frequency before Duty");
        double d = evd(a1); if(d < 0 || d > 100) lerr("Pin: Duty must be between 0 and 100");
        PST[n].duty = d; snprintf(t, sizeof t, "[pin %lld] PWM %g Hz, duty %g%%", n, PST[n].freq, PST[n].duty); out(t);
      }
      else if(!strcasecmp(c, "analog")){ double v = evd(a1); if(v < 0 || v > 3.3) lerr("Pin: Analog must be between 0 and 3.3 (volts)"); PST[n].analog = v; }
      else if(!strcasecmp(c, "adc")){
        into_need(x); int bits = *a1 ? (int)evi(a1) : 10; if(bits < 2 || bits > 16) lerr("Pin: ADC bits must be between 2 and 16");
        double v;
        if(S.hw){ need_perm(S.allow_pins, "Pin", "--allow-pins"); const char *dv = og(x, "dev"); v = adc_hw((int)n, dv ? (int)evi(dv) : 0); }   /* real: raw driver counts */
        else v = floor(PST[n].analog / 3.3 * (double)((1 << bits) - 1) + 0.5);                                                         /* virtual: Analog volts -> counts */
        into(x, Vn(v));
      }
      else if(!strcasecmp(c, "safe")){
        if(!strcasecmp(a1, "low")) PST[n].safe = 1; else if(!strcasecmp(a1, "high")) PST[n].safe = 2; else if(!strcasecmp(a1, "off")) PST[n].safe = 0;
        else lerr("Pin: Safe must be Low, High or Off");
        if(PST[n].safe) install_crash_handlers();
      }
      else if(oi_ == 0) lerr("Pin: use Mode, Set, Toggle, Read, PWM, Duty, ADC, Analog or Safe");
      /* later options (Into, Dev ...) belong to the first one */
    }
    break;
  }
  case K_surface: {
    const char *w = hw_(x, 1), *sid = og(x, "id"); if(!sid || !*sid) lerr("Surface: missing Id");
    if(!strcasecmp(w, "new")){ const char *ws = og(x, "w"), *hs = og(x, "h"); FB *f = fb_new(evd(ws ? ws : "64"), evd(hs ? hs : "64"));
      for(int i = 0; i < S.nsurf; i++) if(S.surf[i].id && !strcmp(S.surf[i].id, sid)){ S.surf[i].fb = f; goto surf_done; }
      if(S.nsurf >= 64) lerr("Too many surfaces"); S.surf[S.nsurf].id = xs(sid); S.surf[S.nsurf].fb = f; S.nsurf++; }
    else if(!strcasecmp(w, "free")){ for(int i = 0; i < S.nsurf; i++) if(S.surf[i].id && !strcmp(S.surf[i].id, sid)){ free(S.surf[i].id); S.surf[i].id = NULL; } }
    else lerr("Surface: use New or Free");
    surf_done: break;
  }
  case K_exec: {
    const char *fo = og(x, "file"); char *fe = fm(fo ? fo : ""), *j = pjoin(*S.path ? S.path : S.root_dir, fe), *f = normpath(j); free(j); free(fe);   /* relative to the program folder, like Host: */
    const char *fro = og(x, "from"); char *fr = lowerdup(fro && *fro ? fro : "host"); volatile int code = 0; SL *volatile nodes = NULL;
    { jmp_buf jb, *old = T->jb; T->jb = &jb; if(!setjmp(jb)){ nodes = load(f, fr); T->jb = old; } else { T->jb = old; code = 1; char m[1200]; snprintf(m, sizeof m, "[%s] ERROR %s", f, T->err); out(m); } }
    if(nodes){
      int pid = ++S.pid; Scope *cs = scope_new(NULL); cs->xd = 1; const char *ao = og(x, "args"); char *ar = fm(ao ? ao : ""); sdecl(cs, "args", Vs(ar), -1); free(ar);
      reg_defs(nodes, cs, cs);
      if(og(x, "bg")){ S.tid++; const char *io = og(x, "id"); char *id = io ? fm(io) : xs(""); char dn[300]; snprintf(dn, sizeof dn, "%s#%d", f, S.tid); start_task(*id ? id : dn, nodes, cs, pid, -1); free(id); }
      else {
        char *p0 = S.path; S.path = pdirname(f); jmp_buf jb, *old = T->jb; T->jb = &jb; volatile int st = 0;
        if(!setjmp(jb)){ st = ex(nodes, cs); T->jb = old; } else { T->jb = old; code = 1; char m[1200]; snprintf(m, sizeof m, "[%s] ERROR %s", f, T->err); out(m); }
        S.path = p0; killproc(pid); if(st == ST_STOP) return ST_STOP;
      }
    }
    T->cur = sc; into(x, Vn(code)); break;
  }
  default: lerr("Command not implemented: %s", h->v[0]);
  }
  return ST_OK;
}

/* ---------------------------------------------------------------- arranque */
static int alive_events(void){ if(S.win.on && !S.win.closed) return 1; if(S.nstdin) return 1; if(S.npinh) return 1; for(int i = 0; i < S.ntasks; i++) if(S.tasks[i]->on) return 1; return 0; }
static void halt_all(void){ S.stop = 1; for(int i = 0; i < S.ntasks; i++) S.tasks[i]->stop = 1; }
static void wait_events(void){
  present();
  if(alive_events() && !S.stop){ out(S.win.on ? (S.win.native ? "Window open: close the window or press Ctrl+C to exit" : "Window open: close the browser tab or press Ctrl+C to exit") : "Waiting for events (Ctrl+C to exit)"); while(alive_events() && !S.stop){ present_maybe(); nap(50000); } }
}
/* ---- v2.1: safe outputs + watchdog ----
 * Pin:N("Safe;Low") marks an output as "safe when something goes wrong". Those pins are driven to their safe level when the watchdog
 * expires, when the program ends (normally or with an error), on Ctrl+C / kill, and on a crash (segmentation fault). */
static void apply_safe(int from_signal){
  for(int n = 0; n < 64; n++) if(PST[n].safe){
    int v = PST[n].safe == 2, cur = S.hw ? gpio_rd(n) : S.pins[n];
    if(PST[n].pwm){ PST[n].pwm = 0; pwm_run[n] = 0; }
    S.pins[n] = v; if(S.hw) gpio_wr(n, v);
    if(!from_signal && cur != v){ char t[80]; snprintf(t, sizeof t, "[safe] pin %d = %d", n, v); out(t); }
  }
}
static void pwm_stop_all(void){ for(int n = 0; n < 64; n++){ if(pwm_run[n]) pwm_hw_stop(n); PST[n].pwm = 0; } }
static int crash_inst;
static void crash_h(int sg){ apply_safe(1); signal(sg, SIG_DFL); raise(sg); }
static void install_crash_handlers(void){
  if(crash_inst) return; crash_inst = 1;
  signal(SIGSEGV, crash_h); signal(SIGFPE, crash_h); signal(SIGABRT, crash_h);
#ifdef SIGBUS
  signal(SIGBUS, crash_h);
#endif
}
/* Watchdog("Ms;500") arms it; the program must call Watchdog("Feed") more often than that. If it does not (a hang, an endless loop
 * that forgot to feed), the safe outputs are applied once. Watchdog("Off") disarms; Watchdog("Status","Into;n") = times it fired. */
static struct { volatile int armed, fired; volatile double ms, last; int started; } WD;
static void *wd_main(void *a){
  (void)a;
  for(;;){
    usleep(1000);
    if(WD.armed && (now() - WD.last) * 1000.0 > WD.ms){
      WD.armed = 0; WD.fired++; apply_safe(0);
      char t[100]; snprintf(t, sizeof t, "[WATCHDOG] no Feed in %.0f ms: safe outputs applied", WD.ms); out(t);
    }
  }
  return NULL;
}
static void do_watchdog(Stmt *x){
  const char *k = x->no ? x->o[0].v[0] : "";
  if(!strcasecmp(k, "feed")){ WD.last = now(); }
  else if(!strcasecmp(k, "off")){ WD.armed = 0; }
  else if(!strcasecmp(k, "status")){ into_need(x); into(x, Vn(WD.fired)); }
  else if(!strcasecmp(k, "ms")){
    double ms = evd(x->ov[0]); if(ms < 10 || ms > 600000) lerr("Watchdog: Ms must be between 10 and 600000");
    WD.ms = ms; WD.last = now(); WD.armed = 1; install_crash_handlers();
    if(!WD.started){ WD.started = 1; pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, (size_t)8 << 20); pthread_create(&th, &at, wd_main, NULL); }
  } else lerr("Watchdog: use Ms;n (arm), Feed, Off or Status");
}

static void finish_run(void){
  pwm_stop_all(); apply_safe(0);
  present(); halt_all(); nap(50000);
  if(S.show_end && S.fb){ char *r = fb_render(S.fb, S.ansi); out(r); free(r); }
  if(S.png && S.fb){ fb_png(S.fb, S.png); char m[600]; snprintf(m, sizeof m, "[screen saved to %s]", S.png); out(m); }
}
/* devuelve 0 ok, 1 stop, 2 error */
static int run_nodes(SL *nodes){
  jmp_buf jb; T->jb = &jb; int r = 0;
  reg_defs(nodes, S.root, S.root);
  if(!setjmp(jb)){ if(S.forcewin) win_ensure(); int st = ex(nodes, S.root); if(st == ST_STOP) r = 1; else wait_events(); }
  else r = 2;
  return r;
}
static void sigint(int s){ (void)s; S.gotint = 1; S.stop = 1; }
static int dprint(DV *d, const char *pre, int off){ if(d->n > 1) qsort(d->v, d->n, sizeof(Diag), dcmp); for(int i = 0; i < d->n; i++) printf("%s l.%d: %s\n", pre, d->v[i].n - off, d->v[i].m); return d->n; }
static void exec_src(const char *text, const char *name){
  DV E = {0}, W = {0}; SL *nodes = calloc(1, sizeof(SL));
  if(parse(text, name, &E, &W, nodes)) chk(nodes, &E, &W, &S.chkst);
  dprint(&W, "WARNING", 1); dprint(&E, "ERROR", 1);
  if(E.n) return;
  jmp_buf jb; T->jb = &jb; reg_defs(nodes, S.root, S.root);
  if(!setjmp(jb)){ int st = ex(nodes, S.root); if(st == ST_STOP){ S.stop = 0; puts("(stop)"); } }
  else { printf("ERROR %s\n", T->err); T->depth = 0; free(S.path); S.path = xs(""); }
  fflush(stdout);
}
static void repl(const char *lang){
  printf("Logl %s - REPL <%s>. An empty line runs the block; :quit exits.\n", LOGL_VERSION, lang);
  Buf buf = {0}; int depth = 0, nb = 0; char *last = NULL;
  for(;;){
    printf(nb ? "... " : "%s> ", lang); fflush(stdout);
    char *line = readline_nogil(); if(!line){ puts(""); break; }
    char *t = strip_dup(line);
    if(!strcmp(t, ":quit") || !strcmp(t, ":q") || !strcmp(t, "exit") || !strcmp(t, "quit")){ free(t); free(line); break; }
    int flushn = 0;
    if(nb && depth <= 0 && last && !strcmp(last, "}") && strncasecmp(t, "else", 4) && strncasecmp(t, "elseif", 6) && strncasecmp(t, "catch", 5)) flushn = 1;
    if(flushn || !*t){
      if(nb){ Buf s = {0}; char hd[64]; snprintf(hd, sizeof hd, "<%s>\n", lang); bs(&s, hd); bs(&s, buf.s); char nm[64]; snprintf(nm, sizeof nm, "repl.%s", lang); exec_src(s.s, nm); free(s.s); free(buf.s); buf.s = NULL; buf.n = buf.cap = 0; nb = 0; depth = 0; free(last); last = NULL; }
      if(!*t){ free(t); free(line); continue; }
    }
    bs(&buf, line); bc(&buf, '\n'); nb++; free(last); last = xs(t);
    int tl = (int)strlen(t); if(!strcmp(t, "}")) depth--; else if(tl && t[tl - 1] == '{') depth++;
    if(depth <= 0 && strcmp(t, "}")){
      Buf s = {0}; char hd[64]; snprintf(hd, sizeof hd, "<%s>\n", lang); bs(&s, hd); bs(&s, buf.s); char nm[64]; snprintf(nm, sizeof nm, "repl.%s", lang); exec_src(s.s, nm); free(s.s);
      free(buf.s); buf.s = NULL; buf.n = buf.cap = 0; nb = 0; depth = 0; free(last); last = NULL;
    }
    free(t); free(line);
  }
  if(nb){ Buf s = {0}; char hd[64]; snprintf(hd, sizeof hd, "<%s>\n", lang); bs(&s, hd); bs(&s, buf.s); char nm[64]; snprintf(nm, sizeof nm, "repl.%s", lang); exec_src(s.s, nm); }
  halt_all();
}

static void usage(void){
  puts("Logl " LOGL_VERSION " - Log+/Log-/Log++/LogAll interpreter\n"
       "usage: logl [file] [--png X] [--no-wait] [--check] [--root DIR] [--show] [--ansi] [--plain]\n"
       "             [--strict] [--repl] [--lang log+|log-|log++|logall] [--hw] [--version]\n"
       "             [--window[=native|browser|auto]] [--no-window] [--no-browser] [--port N] [--no-bytecode]\n"
       "             [--ram KB] [--allow-raw] [--allow-disk] [--allow-pins] [--allow-net] [--allow-all]\n"
       "       logl pkg list | logl pkg install NAME\n"
       "  Graphics, events and UI programs open a native window (X11, Windows, Linux framebuffer); if none is available they use your web browser (local only).\n"
       "  --window=browser forces the browser window; --window=native forces the native one (also LOGL_WINDOW=native|browser).\n"
       "  --no-window  never open a window (G3D/Screen still render, e.g. with --png)\n"
       "  --no-browser print the window address instead of opening the browser\n"
       "  with no file it opens the interactive REPL.\n"
       "  v2.0: Host file tools, G3D (OBJ, Pick, Orbit, z-buffer), UI TextArea/Dropdown/List, Mem/Math bit tools (see README_v2.md)\n"
       "  --hw  enables REAL hardware access (Reg, Port, Pin). Linux only; may need root.\n"
       "  Permissions (v2.1): files are confined to the program folder (--root) unless --allow-disk;\n"
       "  real Pin access needs --hw AND --allow-pins; --allow-net enables Net:, Http:, Mqtt: and On:Net;\n"
       "  --allow-all = disk + pins + net + raw (it does not imply --hw).\n"
       "  --fake-gpio runs the real-hardware pin code on a GPIO simulated in memory (for tests, no board needed).");
}
/*BARE-BEGIN*/
/* ================================================================ v2.4: logl --bare  (Log- -> freestanding C, x86-64)
   Compiles a Log- program into C that uses the runtime in os/bare (rt.h).  All numbers are double, typed variables are
   truncated on assignment exactly like the interpreter does (u8,u16,u32,i32,f32,f64), strings are char[256]. */
typedef struct { char *n; int ty, arr, len; } BV;
typedef struct { char *n; int np; } BF;
typedef struct { BV *v; int nv, cap; int isfn, top; } BC;      /* one C function being generated */
static struct {
  Buf glob, proto, funcs, main_;
  BV *gv; int ngv, gcap; BF *fn; int nfn, fcap;
  BC *c; int nh, nuid; int ntimers; char *file; int uid;
} BG;
static const char *BCT[] = {"uint8_t", "uint16_t", "uint32_t", "int32_t", "float", "double", "char"};
static void bpf(Buf *b, const char *f, ...){ char t[4096]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); bs(b, t); }
static void bfail(Stmt *x, const char *f, ...){
  char t[1024]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a);
  fprintf(stderr, "ERROR %s l.%d: %s\n", BG.file ? BG.file : "?", x ? x->n : 0, t); exit(2);
}
static Stmt *BX;   /* statement being generated (for error messages) */
static BV *bfind(const char *n){
  if(BG.c) for(int i = 0; i < BG.c->nv; i++) if(!strcmp(BG.c->v[i].n, n)) return &BG.c->v[i];
  for(int i = 0; i < BG.ngv; i++) if(!strcmp(BG.gv[i].n, n)) return &BG.gv[i];
  return NULL;
}
static int bislocal(BV *v){ if(BG.c) for(int i = 0; i < BG.c->nv; i++) if(&BG.c->v[i] == v) return 1; return 0; }
static const char *bcn(BV *v, char *t, size_t n){ snprintf(t, n, "%c_%s", bislocal(v) ? 'l' : 'g', v->n); return t; }
static BV *badd(BV **vv, int *nv, int *cap, const char *n, int ty, int arr, int len){
  if(*nv == *cap){ *cap = *cap ? *cap * 2 : 16; *vv = xr(*vv, *cap * sizeof(BV)); }
  BV *v = &(*vv)[(*nv)++]; v->n = xs(n); v->ty = ty; v->arr = arr; v->len = len; return v;
}
static BF *bfn(const char *n){ for(int i = 0; i < BG.nfn; i++) if(!strcmp(BG.fn[i].n, n)) return &BG.fn[i]; return NULL; }
static char *bq(const char *s){   /* C string literal */
  Buf b = {0}; bc(&b, '"');
  for(const unsigned char *p = (const unsigned char *)s; *p; p++){
    if(*p == '"' || *p == '\\'){ bc(&b, '\\'); bc(&b, *p); } else if(*p == '\n') bs(&b, "\\n"); else if(*p < 32 || *p > 126){ char t[8]; snprintf(t, sizeof t, "\\%03o", *p); bs(&b, t); } else bc(&b, *p);
  }
  bc(&b, '"'); return btake(&b);
}
static char *bsf(const char *f, ...){ char t[8192]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); return xs(t); }
static const char *BMF[] = {"abs","floor","ceil","round","trunc","sqrt","pow","min","max","sign","clamp","random","bit","lo32","hi32","rol","ror","bswap","popcount","clz","ctz","wrap8","wrap16","wrap32","sext8","sext16","sext32","bswap16","fround",NULL};
static int bmf(const char *n){ for(int i = 0; BMF[i]; i++) if(!strcmp(BMF[i], n)) return 1; return 0; }
static char *bex(Node *n, int *k);
static char *bnum(Node *n){ int k; char *s = bex(n, &k); if(k == 's') bfail(BX, "a text value was used where a number is needed"); return s; }
static char *bstr(Node *n){ int k; char *s = bex(n, &k); if(k != 's') bfail(BX, "a number was used where text is needed"); return s; }
static char *bex(Node *n, int *k){
  *k = 'd';
  switch(n->k){
  case 'n': { char t[64]; snprintf(t, sizeof t, "%.17g", n->n); if(!strpbrk(t, ".eEn")) strcat(t, ".0"); return xs(t); }
  case 's': *k = 's'; return bq(n->s);
  case 'i': {
    if(!strcmp(n->s, "true")){ *k = 'b'; return xs("1.0"); } if(!strcmp(n->s, "false")){ *k = 'b'; return xs("0.0"); }
    if(!strcmp(n->s, "mx") && !bfind("mx")) return xs("rt_mx"); if(!strcmp(n->s, "my") && !bfind("my")) return xs("rt_my"); if(!strcmp(n->s, "mb") && !bfind("mb")) return xs("rt_mb");
    if(!strcmp(n->s, "key") && !bfind("key")){ *k = 's'; return xs("rt_key"); }
    BV *v = bfind(n->s); if(!v) bfail(BX, "Undeclared variable: %s", n->s);
    if(v->arr) bfail(BX, "%s is an array: use %s[index]", n->s, n->s);
    char c[300]; bcn(v, c, sizeof c);
    if(v->ty == 6){ *k = 's'; return xs(c); }
    return bsf("((double)%s)", c);
  }
  case '.': {
    if(!strcmp(n->s, "length")){
      if(n->a->k == 'i'){ BV *v = bfind(n->a->s); if(v && v->arr) return bsf("%d.0", v->len); }
      int ko; char *ob = bex(n->a, &ko);
      if(ko == 's'){ char *r = bsf("((double)rt_strlen(%s))", ob); free(ob); return r; }
      free(ob);
    }
    bfail(BX, "Property .%s is not supported in Log- bare mode", n->s);
  }
  case '[': {
    if(n->a->k == 'i' && !strcmp(n->a->s, "keys") && !bfind("keys")){ char *s = bstr(n->b); char *r = bsf("rt_keydown(%s)", s); free(s); return r; }
    if(n->a->k != 'i') bfail(BX, "Only name[index] is supported (one dimension)");
    BV *v = bfind(n->a->s); if(!v) bfail(BX, "Undeclared variable: %s", n->a->s);
    if(!v->arr) bfail(BX, "%s is not an array", n->a->s);
    char c[300]; bcn(v, c, sizeof c); char *i = bnum(n->b);
    char *r = bsf("((double)%s[RT_IX(%s, %d)])", c, i, v->len); free(i); return r;
  }
  case 'C': {
    if(n->a->k == '.' && !(n->a->a->k == 'i' && !strcmp(n->a->a->s, "Math"))){            /* text methods: s.slice(a,b) s.charCodeAt(i) s.includes(t) s.indexOf(t) s.trim() s.toUpperCase() s.toLowerCase() */
      int ko; char *ob = bex(n->a->a, &ko);
      if(ko == 's'){
        const char *m = n->a->s; char *r = NULL; char *ar[2] = {NULL, NULL};
        if(!strcmp(m, "slice")){ if(n->na < 1 || n->na > 2) bfail(BX, "slice needs 1 or 2 numbers"); ar[0] = bnum(n->args[0]); if(n->na > 1) ar[1] = bnum(n->args[1]); *k = 's';
          r = bsf("rt_slice(%s, %s, %s, %d)", ob, ar[0], ar[1] ? ar[1] : "0", n->na > 1); }
        else if(!strcmp(m, "charCodeAt")){ if(n->na != 1) bfail(BX, "charCodeAt needs an index"); ar[0] = bnum(n->args[0]); r = bsf("rt_charcode(%s, %s)", ob, ar[0]); }
        else if(!strcmp(m, "includes") || !strcmp(m, "indexOf")){ if(n->na != 1) bfail(BX, "%s needs a text", m); ar[0] = bstr(n->args[0]); r = bsf("rt_%s(%s, %s)", m[0] == 'i' && m[1] == 'n' && m[2] == 'c' ? "includes" : "indexof", ob, ar[0]); if(m[1] == 'n' && m[2] == 'c') *k = 'b'; }
        else if(!strcmp(m, "trim") || !strcmp(m, "toUpperCase") || !strcmp(m, "toLowerCase")){ *k = 's'; r = bsf("rt_%s(%s)", m[0] == 't' && m[1] == 'r' ? "trim" : m[2] == 'U' ? "upper" : "lower", ob); }
        else bfail(BX, "Text method .%s is not supported in bare mode", m);
        free(ob); free(ar[0]); free(ar[1]); return r;
      }
      free(ob);
    }
    const char *fnm = NULL;
    if(n->a->k == 'i') fnm = n->a->s; else if(n->a->k == '.' && n->a->a->k == 'i' && !strcmp(n->a->a->s, "Math")) fnm = n->a->s;
    if(!fnm) bfail(BX, "This kind of call is not supported");
    char *av[8]; int na = n->na; if(na > 8) bfail(BX, "Too many arguments");
    BF *f = n->a->k == 'i' ? bfn(fnm) : NULL;
    for(int i = 0; i < na; i++) av[i] = bnum(n->args[i]);
    Buf b = {0};
    if(f){
      if(f->np != na) bfail(BX, "%s expects %d argument(s) and got %d", fnm, f->np, na);
      bpf(&b, "f_%s(", fnm); for(int i = 0; i < na; i++){ if(i) bs(&b, ", "); bs(&b, av[i]); } bc(&b, ')');
    } else if(bmf(fnm)){
      bpf(&b, "rt_m_%s(", fnm); for(int i = 0; i < na; i++){ if(i) bs(&b, ", "); bs(&b, av[i]); } bc(&b, ')');
    } else bfail(BX, "Unknown function: %s", fnm);
    for(int i = 0; i < na; i++) free(av[i]);
    return btake(&b);
  }
  case 'u': {
    char *a = bnum(n->a); char *r;
    if(n->op == '-') r = bsf("(-%s)", a); else if(n->op == '+') r = bsf("(%s)", a);
    else if(n->op == '!'){ r = bsf("((double)(%s == 0))", a); *k = 'b'; } else r = bsf("rt_bnot(%s)", a);
    free(a); return r;
  }
  case '?': { char *c = bnum(n->a); int k1, k2; char *a = bex(n->b, &k1), *b = bex(n->c, &k2); if(k1 != k2) bfail(BX, "Both branches of ?: must have the same type (both numbers, both booleans or both text)"); *k = k1; char *r = bsf("((%s != 0) ? %s : %s)", c, a, b); free(c); free(a); free(b); return r; }
  case 'B': {
    int ka, kb; char *a = bex(n->a, &ka), *b = bex(n->b, &kb), *r = NULL; int o = n->op;
    if((o == O_AND || o == O_OR) && ka != 's' && kb != 's'){
      if(ka != kb) bfail(BX, "&& and || need both sides to be booleans (comparisons) or both numbers");
      *k = ka; r = o == O_AND ? bsf("((%s == 0) ? %s : %s)", a, a, b) : bsf("((%s != 0) ? %s : %s)", a, a, b);
      free(a); free(b); return r;
    }
    if(o == O_EQ || o == O_SEQ || o == O_NE || o == O_SNE || o == O_LT || o == O_GT || o == O_LE || o == O_GE) *k = 'b';
    if(ka == 's' || kb == 's'){
      if(ka != kb) bfail(BX, "Cannot compare text with a number");
      if(o == O_EQ || o == O_SEQ) r = bsf("((double)rt_streq(%s, %s))", a, b);
      else if(o == O_NE || o == O_SNE) r = bsf("((double)!rt_streq(%s, %s))", a, b);
      else if(o == O_LT || o == O_GT || o == O_LE || o == O_GE) r = bsf("((double)(rt_strcmp(%s, %s) %s 0))", a, b, o == O_LT ? "<" : o == O_GT ? ">" : o == O_LE ? "<=" : ">=");
      else bfail(BX, "Text values only support == != < > <= >= here (use Print/Text with {} to join text)");
    } else switch(o){
      case O_ADD: r = bsf("(%s + %s)", a, b); break; case O_SUB: r = bsf("(%s - %s)", a, b); break;
      case O_MUL: r = bsf("(%s * %s)", a, b); break; case O_DIV: r = bsf("(%s / %s)", a, b); break;
      case O_MOD: r = bsf("rt_fmod(%s, %s)", a, b); break; case O_POW: r = bsf("rt_pow(%s, %s)", a, b); break;
      case O_EQ: case O_SEQ: r = bsf("((double)(%s == %s))", a, b); break; case O_NE: case O_SNE: r = bsf("((double)(%s != %s))", a, b); break;
      case O_LT: r = bsf("((double)(%s < %s))", a, b); break; case O_GT: r = bsf("((double)(%s > %s))", a, b); break;
      case O_LE: r = bsf("((double)(%s <= %s))", a, b); break; case O_GE: r = bsf("((double)(%s >= %s))", a, b); break;
      case O_NC: r = bsf("(%s)", a); break;
      case O_BAND: r = bsf("rt_band(%s, %s)", a, b); break; case O_BOR: r = bsf("rt_bor(%s, %s)", a, b); break; case O_XOR: r = bsf("rt_bxor(%s, %s)", a, b); break;
      case O_SHL: r = bsf("rt_shl(%s, %s)", a, b); break; case O_SHR: r = bsf("rt_shr(%s, %s)", a, b); break; case O_USHR: r = bsf("rt_ushr(%s, %s)", a, b); break;
      default: bfail(BX, "Operator not supported"); r = NULL;
    }
    free(a); free(b); return r;
  }
  }
  bfail(BX, "This expression is not supported in Log- bare mode (lists of values, objects)"); return NULL;
}
static char *bexs(const char *e, int *k){ return bex(compile(e), k); }
static char *bnums(const char *e){ return bnum(compile(e)); }
static const char *bog(Stmt *x, const char *k){ return og(x, k); }
/* "text with {expr}" -> C statements that fill the string builder */
static void bfmt(Buf *o, const char *t, const char *ind){
  bpf(o, "%ssb_reset();\n", ind);
  Buf lit = {0};
  for(const char *p = t; *p; ){
    if(*p == '{'){
      const char *e = strchr(p + 1, '}');
      if(e && e > p + 1){
        if(lit.n){ char *l = btake(&lit); char *q = bq(l); bpf(o, "%ssb_s(%s);\n", ind, q); free(l); free(q); memset(&lit, 0, sizeof lit); }
        char *in = xsn(p + 1, e - p - 1); int k; char *c = bexs(in, &k);
        bpf(o, "%s%s(%s);\n", ind, k == 's' ? "sb_s" : k == 'b' ? "sb_b" : "sb_n", c); free(c); free(in); p = e + 1; continue;
      }
    }
    bc(&lit, *p++);
  }
  if(lit.n){ char *l = btake(&lit); char *q = bq(l); bpf(o, "%ssb_s(%s);\n", ind, q); free(l); free(q); }
}
/* value of Var/Set/Return/Into: text -> kind 's' (code that builds sb first), value -> expression */
static char *bval(Stmt *x, Buf *o, const char *ind, int *k){
  const char *t = bog(x, "text");
  if(t){ bfmt(o, t, ind); *k = 's'; return xs("sb_get()"); }
  t = bog(x, "value"); if(t) return bexs(t, k);
  if(x->a.n) return bexs(x->a.v[0], k);
  *k = 'd'; return xs("0.0");
}
static char *bcast(int ty, const char *e){
  switch(ty){
  case 0: return bsf("(uint8_t)rt_L(%s)", e); case 1: return bsf("(uint16_t)rt_L(%s)", e);
  case 2: return bsf("(uint32_t)rt_L(%s)", e); case 3: return bsf("(int32_t)rt_L(%s)", e);
  case 4: return bsf("(float)(%s)", e); default: return bsf("(%s)", e);
  }
}
static void bassign(Buf *o, const char *ind, BV *v, const char *idx, const char *e, int k){
  char c[300]; bcn(v, c, sizeof c);
  if(v->ty == 6){
    if(k != 's') bfail(BX, "%s is text: assign text to it", v->n);
    if(v->arr) bfail(BX, "Arrays of text are not supported");
    bpf(o, "%srt_scpy(%s, 256, %s);\n", ind, c, e); return;
  }
  if(k == 's') bfail(BX, "%s is a number: cannot assign text to it", v->n);
  char *cs = bcast(v->ty, e);
  if(v->arr){ if(!idx) bfail(BX, "%s is an array: use Index", v->n); bpf(o, "%s%s[RT_IX(%s, %d)] = %s;\n", ind, c, idx, v->len, cs); }
  else bpf(o, "%s%s = %s;\n", ind, c, cs);
  free(cs);
}
static BV *bvar(const char *n){ BV *v = bfind(n); if(!v) bfail(BX, "Undeclared variable: %s", n); return v; }
static void binto(Stmt *x, Buf *o, const char *ind, const char *e){
  const char *to = bog(x, "into"); if(!to) return;
  bassign(o, ind, bvar(to), NULL, e, 'd');
}
static int bconst(Node *n, double *v){
  if(n->k == 'n'){ *v = n->n; return 1; }
  if(n->k == 'u' && n->op == '-' && n->a->k == 'n'){ *v = -n->a->n; return 1; }
  if(n->k == 'B'){ double a, b; if(!bconst(n->a, &a) || !bconst(n->b, &b)) return 0;
    switch(n->op){ case O_ADD: *v = a + b; return 1; case O_SUB: *v = a - b; return 1; case O_MUL: *v = a * b; return 1; case O_DIV: if(b){ *v = a / b; return 1; } } }
  return 0;
}
static void bgs(SL *l, Buf *o, int ind);
static void bdecl(Buf *o, BV *v, const char *pfx);
static void bdeclvar(Stmt *x, int toplevel){
  /* register the variable (globals are registered by the pre-scan, locals while generating) */
  (void)toplevel; (void)x;
}
static void bvarstmt(Stmt *x, Buf *o, const char *ind){
  const char *n = x->h.v[x->h.n - 1]; int ty = x->h.n > 2 ? typidx(x->h.v[1]) : 5;
  if(x->h.n > 2 && ty < 0) bfail(x, "Unknown type: %s (use u8, u16, u32, i32, f32, f64, str)", x->h.v[1]);
  const char *lst = bog(x, "list"), *sz = bog(x, "size");
  BV *v = bfind(n);
  if(v && BG.c && !BG.c->top && !bislocal(v)) v = NULL;           /* a local shadows a global */
  if(!v){
    int arr = 0, len = 0;
    if(lst || sz){
      arr = 1;
      if(lst){ SV p = {0}; char *t = strip_dup(lst); if(*t) sp_split(lst, &p); free(t); len = p.n; }
      else { double d; if(!bconst(compile(sz), &d) || d < 1 || d > 1048576) bfail(x, "The size of an array must be a constant between 1 and 1048576"); len = (int)d; }
      if(len < 1) bfail(x, "Empty arrays are not supported");
      if(ty == 6) bfail(x, "Arrays of text are not supported");
    }
    if(BG.c && !BG.c->top) v = badd(&BG.c->v, &BG.c->nv, &BG.c->cap, n, ty, arr, len);
    else v = badd(&BG.gv, &BG.ngv, &BG.gcap, n, ty, arr, len);
  }
  if(lst || sz){
    char c[300]; bcn(v, c, sizeof c);
    if(lst){
      SV p = {0}; sp_split(lst, &p);
      for(int i = 0; i < p.n; i++){ int k; char *e = bexs(p.v[i], &k); char *i_ = bsf("%d.0", i); BX = x; bassign(o, ind, v, i_, e, k); free(e); free(i_); }
    } else {
      const char *fl = bog(x, "fill"); int k; char *e = bexs(fl && *fl ? fl : "0", &k);
      bpf(o, "%sfor(int i_ = 0; i_ < %d; i_++) %s[i_] = %s;\n", ind, v->len, c, (char *)(k == 's' ? "0" : bcast(v->ty, e)));
      free(e);
    }
    return;
  }
  int k; char *e = bval(x, o, ind, &k);
  if(x->a.n == 0 && !bog(x, "value") && !bog(x, "text")){   /* Var:x() with no value */
    free(e); e = v->ty == 6 ? xs("\"\"") : xs("0.0"); k = v->ty == 6 ? 's' : 'd';
  }
  bassign(o, ind, v, NULL, e, k); free(e);
}
static void bset(Stmt *x, Buf *o, const char *ind){
  BV *v = bvar(x->h.v[x->h.n - 1]); const char *ix = bog(x, "index");
  if(bog(x, "key") || bog(x, "dict")) bfail(x, "Dictionaries are not supported in Log- bare mode");
  int k; char *e = bval(x, o, ind, &k); char *i = ix ? bnums(ix) : NULL;
  if(ix && strchr(ix, ',')) bfail(x, "Only one index is supported");
  bassign(o, ind, v, i, e, k); free(e); free(i);
}
static char *bcol(Stmt *x){
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "color")){
    SV *p = &x->o[i]; int n = p->n - 1; char **v = p->v + 1;
    if(n > 0 && !strcasecmp(v[0], "rgb")){ v++; n--; }
    if(n >= 3){ char *r = bnums(v[0]), *g = bnums(v[1]), *b = bnums(v[2]); char *s = bsf("RT_RGB(%s, %s, %s)", r, g, b); free(r); free(g); free(b); return s; }
    if(n > 0 && v[0][0] == '#' && strlen(v[0]) == 7){ unsigned r, g, b; if(sscanf(v[0] + 1, "%2x%2x%2x", &r, &g, &b) == 3) return bsf("RT_RGB(%u, %u, %u)", r, g, b); }
    if(n > 0){
      static const struct { const char *n; int r, g, b; } NC[] = {{"white",255,255,255},{"black",0,0,0},{"red",255,0,0},{"green",0,200,0},{"blue",0,0,255},{"yellow",255,255,0},{"cyan",0,255,255},{"magenta",255,0,255},{"gray",128,128,128},{"grey",128,128,128},{"orange",255,165,0},{"purple",128,0,128},{"pink",255,192,203},{"brown",139,69,19},{NULL,0,0,0}};
      for(int j = 0; NC[j].n; j++) if(!strcasecmp(NC[j].n, v[0])) return bsf("RT_RGB(%d, %d, %d)", NC[j].r, NC[j].g, NC[j].b);
    }
    bfail(x, "Unknown color (use Color;r;g;b, Color;#rrggbb or a basic color name)");
  }
  for(int i = 0; i < x->no; i++) if(!strcasecmp(x->o[i].v[0], "write")){
    char *c[3] = {xs("0"), xs("0"), xs("0")};
    for(int j = 1; j < x->o[i].n; j++){ char *eq = strchr(x->o[i].v[j], '='); if(!eq) continue; int q = toupper((unsigned char)x->o[i].v[j][0]); int ix = q == 'R' ? 0 : q == 'G' ? 1 : q == 'B' ? 2 : -1; if(ix >= 0){ free(c[ix]); c[ix] = bnums(eq + 1); } }
    return bsf("RT_RGB(%s, %s, %s)", c[0], c[1], c[2]);
  }
  return xs("RT_RGB(255, 255, 255)");
}
static char *bopt(Stmt *x, const char *k, const char *d){ const char *s = bog(x, k); return bnums(s && *s ? s : d); }
static void bscr(Stmt *x, Buf *o, const char *ind){
  static const char *OPS[] = {"pixel","rect","line","circle","clear","resolution","text","blit","get","show",NULL};
  const char *p = NULL;
  for(int i = 0; i < x->h.n && !p; i++) for(int j = 0; OPS[j]; j++) if(!strcasecmp(x->h.v[i], OPS[j])){ p = OPS[j]; break; }
  if(!p) bfail(x, "Unknown screen operation");
  char *a[4] = {0}; for(int i = 0; i < x->a.n && i < 4; i++) a[i] = bnums(x->a.v[i]);
#define NA(n_) do{ if(x->a.n < (n_)) bfail(x, "Screen:%s needs %d argument(s)", p, (n_)); }while(0)
  if(!strcmp(p, "resolution")){
    char *w = xs("320"), *h = xs("180");
    if(x->no && !strcasecmp(x->o[0].v[0], "set")){ if(x->o[0].n > 1){ free(w); w = bnums(x->o[0].v[1]); } if(x->o[0].n > 2){ free(h); h = bnums(x->o[0].v[2]); } }
    else for(int i = 0; i < x->no; i++){ if(!strcasecmp(x->o[i].v[0], "w") && x->o[i].n > 1){ free(w); w = bnums(x->o[i].v[1]); } if(!strcasecmp(x->o[i].v[0], "h") && x->o[i].n > 1){ free(h); h = bnums(x->o[i].v[1]); } }
    bpf(o, "%srt_res(rt_L(%s), rt_L(%s));\n", ind, w, h); free(w); free(h); return;
  }
  if(!strcmp(p, "show")){ bpf(o, "%srt_present();\n", ind); return; }
  if(!strcmp(p, "blit") || !strcmp(p, "get")) bfail(x, "Screen:%s is not supported in bare mode", p);
  if(bog(x, "target")) bfail(x, "Surfaces (Target) are not supported in bare mode");
  char *c = bcol(x); const char *st = bog(x, "style"); int line = st && !strcasecmp(st, "line");
  if(!strcmp(p, "clear")) bpf(o, "%srt_clear(%s);\n", ind, c);
  else if(!strcmp(p, "pixel")){ NA(2); bpf(o, "%srt_pixel(rt_L(%s), rt_L(%s), %s);\n", ind, a[0], a[1], c); }
  else if(!strcmp(p, "rect")){ NA(4); bpf(o, "%srt_rect(rt_L(%s), rt_L(%s), rt_L(%s), rt_L(%s), %s, %d);\n", ind, a[0], a[1], a[2], a[3], c, line); }
  else if(!strcmp(p, "line")){ NA(4); bpf(o, "%srt_line(rt_L(%s), rt_L(%s), rt_L(%s), rt_L(%s), %s);\n", ind, a[0], a[1], a[2], a[3], c); }
  else if(!strcmp(p, "circle")){ NA(3); bpf(o, "%srt_circle(rt_L(%s), rt_L(%s), rt_L(%s), %s, %d);\n", ind, a[0], a[1], a[2], c, !line); }
  else if(!strcmp(p, "text")){
    NA(2); const char *tq = NULL; for(int i = 0; i < x->q.n; i++) if(!strncasecmp(x->q.v[i], "text;", 5)){ tq = x->q.v[i]; break; }
    bpf(o, "%s{\n", ind); char in2[64]; snprintf(in2, sizeof in2, "%s  ", ind); bfmt(o, tq ? tq + 5 : "", in2);
    const char *sz = bog(x, "size"); char *s = sz && *sz ? bnums(sz) : xs("8.0");
    bpf(o, "%s  rt_text(rt_L(%s), rt_L(%s), sb_get(), %s, rt_L(%s));\n%s}\n", ind, a[0], a[1], c, s, ind); free(s);
  }
  free(c); for(int i = 0; i < 4; i++) free(a[i]);
}
static char *bhandler(SL *body, const char *kind);
static void bcallstmt(Stmt *x, Buf *o, const char *ind){
  const char *nm = x->h.n > 1 ? x->h.v[1] : ""; BF *f = bfn(nm);
  if(x->h.n > 2 && !strcasecmp(x->h.v[1], "c")){        /* Call:C:name(a,b)("Into;v") -> C/assembly function: double c_name(double, ...) linked with --with */
    Buf b = {0}; bpf(&b, "c_%s(", x->h.v[2]);
    for(int i = 0; i < x->a.n; i++){ char *e = bnums(x->a.v[i]); if(i) bs(&b, ", "); bs(&b, e); free(e); }
    bc(&b, ')'); char *call = btake(&b);
    char *d = bsf("double c_%s();\n", x->h.v[2]); if(!BG.proto.s || !strstr(BG.proto.s, d)) bs(&BG.proto, d); free(d);
    if(bog(x, "into")) binto(x, o, ind, call); else bpf(o, "%s%s;\n", ind, call);
    free(call); return;
  }
  if(x->h.n > 2) bfail(x, "Modules (Call:alias:fn) are not supported in bare mode; use Call:C:name(...) for C/assembly code linked with --with");
  if(!f) bfail(x, "Function not defined: %s", nm);
  if(x->a.n != f->np) bfail(x, "%s expects %d argument(s) and got %d", nm, f->np, x->a.n);
  Buf b = {0}; bpf(&b, "f_%s(", nm);
  for(int i = 0; i < x->a.n; i++){ char *e = bnums(x->a.v[i]); if(i) bs(&b, ", "); bs(&b, e); free(e); }
  bc(&b, ')'); char *call = btake(&b);
  if(bog(x, "into")) binto(x, o, ind, call); else bpf(o, "%s%s;\n", ind, call);
  free(call);
}
static void bsw(Stmt *x, Buf *o, int ind);
static void bhw(Stmt *x, Buf *o, const char *ind){
  const char *w = x->h.n > 1 ? x->h.v[1] : ""; char *t;
  switch(x->kw){
  case K_port: {
    const char *pt = bog(x, "port"); if(!pt) bfail(x, "Port: missing Port"); int bits = bog(x, "size") ? atoi(bog(x, "size")) : 8;
    if(bits != 8 && bits != 16 && bits != 32) bfail(x, "Port: Size must be 8, 16 or 32");
    char *p = bnums(pt);
    if(!strcasecmp(w, "in")){ char *e = bsf("(double)rt_in%d(rt_L(%s))", bits, p); binto(x, o, ind, e); free(e); }
    else if(!strcasecmp(w, "out")){ const char *vs = bog(x, "value"); if(!vs) bfail(x, "Port: missing Value"); t = bnums(vs); bpf(o, "%srt_out%d(rt_L(%s), rt_L(%s));\n", ind, bits, p, t); free(t); }
    else bfail(x, "Port: use In or Out");
    free(p); return;
  }
  case K_ram: {
    char *ad = bog(x, "addr") ? bnums(bog(x, "addr")) : xs("0.0"); int sz = bog(x, "size") ? atoi(bog(x, "size")) : 4;
    if(!strcasecmp(w, "read")){ char *e = bsf("rt_ram_r(rt_L(%s), %d)", ad, sz); binto(x, o, ind, e); free(e); }
    else if(!strcasecmp(w, "write")){ const char *vs = bog(x, "value"); if(!vs) bfail(x, "Ram:Write needs Value"); t = bnums(vs); bpf(o, "%srt_ram_w(rt_L(%s), %d, rt_U(%s));\n", ind, ad, sz, t); free(t); }
    else if(!strcasecmp(w, "alloc")){ t = bog(x, "size") ? bnums(bog(x, "size")) : xs("4096.0"); char *e = bsf("rt_alloc(rt_L(%s))", t); binto(x, o, ind, e); free(e); free(t); }
    else if(!strcasecmp(w, "free")) bpf(o, "%srt_free(rt_L(%s));\n", ind, ad);
    else if(!strcasecmp(w, "copy")){
      char *f = bnums(bog(x, "from") ? bog(x, "from") : "0"), *to = bnums(bog(x, "to") ? bog(x, "to") : "0"), *l = bnums(bog(x, "len") ? bog(x, "len") : "0");
      bpf(o, "%srt_copy(rt_L(%s), rt_L(%s), rt_L(%s));\n", ind, to, f, l); free(f); free(to); free(l);
    } else bfail(x, "Ram: use Read, Write, Alloc, Free or Copy in bare mode");
    free(ad); return;
  }
  case K_cpu:
    if(!strcasecmp(w, "halt")) bpf(o, "%srt_cpu_halt();\n", ind);
    else if(!strcasecmp(w, "tick")){ binto(x, o, ind, "(double)rt_tick()"); }
    else if(!strcasecmp(w, "id")){
      char *l = bopt(x, "leaf", "0"), *s = bopt(x, "sub", "0");
      bpf(o, "%s{ uint32_t r_[4]; rt_cpuid(rt_L(%s), rt_L(%s), r_);\n", ind, l, s);
      static const char *RN[] = {"eax", "ebx", "ecx", "edx"};
      for(int i = 0; i < 4; i++){ const char *nm = bog(x, RN[i]); if(nm && *nm){ BV *v = bvar(nm); char e[40]; snprintf(e, sizeof e, "(double)r_[%d]", i); char in2[64]; snprintf(in2, sizeof in2, "%s  ", ind); bassign(o, in2, v, NULL, e, 'd'); } }
      const char *vn = bog(x, "vendor"); if(vn && *vn){ char in2[64]; snprintf(in2, sizeof in2, "%s  ", ind); bassign(o, in2, bvar(vn), NULL, "rt_vendor(r_)", 's'); }
      const char *tn = bog(x, "text"); if(tn && *tn){ char in2[64]; snprintf(in2, sizeof in2, "%s  ", ind); bassign(o, in2, bvar(tn), NULL, "rt_ctext(r_)", 's'); }
      bpf(o, "%s}\n", ind); free(l); free(s);
    } else if(!strcasecmp(w, "reset")) bpf(o, "%srt_reset();\n", ind);
    else if(!strcasecmp(w, "poweroff")) bpf(o, "%srt_poweroff();\n", ind);
    else bfail(x, "Cpu: use Id, Tick, Halt, Reset or Poweroff in bare mode");
    return;
  case K_irq:
    if(!strcasecmp(w, "enable")) bpf(o, "%srt_irq_enable(1);\n", ind);
    else if(!strcasecmp(w, "disable")) bpf(o, "%srt_irq_enable(0);\n", ind);
    else {
      char *n = bopt(x, "n", "32");
      if(!strcasecmp(w, "set")){ const char *c = bog(x, "call"); BF *f = c ? bfn(c) : NULL; if(!f) bfail(x, "Irq:Set: Call must name a Def function"); if(f->np) bfail(x, "An interrupt handler cannot take arguments");
        bpf(o, "%srt_irq_set(rt_L(%s), (void(*)(void))f_%s);\n", ind, n, c); }
      else if(!strcasecmp(w, "off")) bpf(o, "%srt_irq_set(rt_L(%s), 0);\n", ind, n);
      else if(!strcasecmp(w, "raise")) bpf(o, "%srt_irq_raise(rt_L(%s));\n", ind, n);
      else if(!strcasecmp(w, "timer")){ char *ms = bopt(x, "ms", "0"); bpf(o, "%srt_irq_timer(rt_L(%s), rt_L(%s));\n", ind, n, ms); free(ms); }
      else bfail(x, "Irq: use Set, Off, Raise, Timer, Enable or Disable");
      free(n);
    }
    return;
  }
}
static void bgs1(Stmt *x, Buf *o, int ind){
  char in[64]; snprintf(in, sizeof in, "%*s", ind * 2, ""); BX = x;
  const char *I = in;
  switch(x->kw){
  case K_var: bvarstmt(x, o, I); break;
  case K_set: bset(x, o, I); break;
  case K_print: case K_serial: {
    const char *q = x->q.n ? x->q.v[0] : ""; if(x->kw == K_serial && !strncasecmp(q, "write;", 6)) q += 6;
    bpf(o, "%s{\n", I); char in2[72]; snprintf(in2, sizeof in2, "%s  ", I); bfmt(o, q, in2); bpf(o, "%s  sb_print();\n%s}\n", I, I); break;
  }
  case K_if: { char *c = bnums(x->a.n ? x->a.v[0] : "0"); bpf(o, "%sif(%s != 0){\n", I, c); free(c); bgs(&x->body, o, ind + 1);
    if(x->alt.n){ bpf(o, "%s} else {\n", I); bgs(&x->alt, o, ind + 1); } bpf(o, "%s}\n", I); break; }
  case K_while: { char *c = bnums(x->a.n ? x->a.v[0] : "0"); bpf(o, "%swhile(%s != 0){\n", I, c); free(c); bgs(&x->body, o, ind + 1); bpf(o, "%s}\n", I); break; }
  case K_repeat: { char *c = bnums(x->a.n ? x->a.v[0] : "0"); int u = BG.uid++;
    bpf(o, "%sfor(long long k%d = 0, n%d = rt_L(%s); k%d < n%d; k%d++){\n", I, u, u, c, u, u, u); free(c); bgs(&x->body, o, ind + 1); bpf(o, "%s}\n", I); break; }
  case K_for: {
    if(x->a.n < 2) bfail(x, "For needs a start and an end");
    const char *vn = x->h.n > 1 ? x->h.v[1] : ""; if(!*vn) bfail(x, "For needs a counter: For:i(0,10)");
    BV *v = bvar(vn); if(v->arr || v->ty == 6) bfail(x, "The For counter must be a number");
    char *a = bnums(x->a.v[0]), *b = bnums(x->a.v[1]), *s = x->a.n > 2 ? bnums(x->a.v[2]) : xs("1.0"); int u = BG.uid++;
    bpf(o, "%s{ double fa%d = %s, fb%d = %s, fs%d = %s; if(fs%d == 0) rt_panic(\"The For step cannot be 0\");\n", I, u, a, u, b, u, s, u);
    bpf(o, "%s  for(double fi%d = fa%d; fs%d > 0 ? fi%d < fb%d : fi%d > fb%d; fi%d += fs%d){\n", I, u, u, u, u, u, u, u, u, u);
    char e[40], in2[72]; snprintf(e, sizeof e, "fi%d", u); snprintf(in2, sizeof in2, "%s    ", I); bassign(o, in2, v, NULL, e, 'd');
    bgs(&x->body, o, ind + 2); bpf(o, "%s  }\n%s}\n", I, I); free(a); free(b); free(s); break;
  }
  case K_loop: bpf(o, "%sfor(;;){\n", I); bgs(&x->body, o, ind + 1); bpf(o, "%s  rt_idle();\n%s}\n", I, I); break;
  case K_setup: bpf(o, "%s{\n", I); bgs(&x->body, o, ind + 1); bpf(o, "%s}\n", I); break;
  case K_break: bpf(o, "%sbreak;\n", I); break;
  case K_continue: bpf(o, "%scontinue;\n", I); break;
  case K_return: {
    if(!BG.c || BG.c->top){ bpf(o, "%srt_stop();\n", I); break; }
    if(!BG.c->isfn){ bpf(o, "%sreturn;\n", I); break; }
    if(x->q.n || x->a.n){ int k; char *e = bval(x, o, I, &k); if(k == 's') bfail(x, "Functions can only return numbers"); bpf(o, "%sreturn %s;\n", I, e); free(e); }
    else bpf(o, "%sreturn 0.0;\n", I);
    break;
  }
  case K_stop: bpf(o, "%srt_stop();\n", I); break;
  case K_panic: { const char *q = x->q.n ? x->q.v[0] : "panic"; char *s = bq(q); bpf(o, "%srt_panic(%s);\n", I, s); free(s); break; }
  case K_def: break;     /* functions are generated separately */
  case K_call: bcallstmt(x, o, I); break;
  case K_wait: {
    if(!x->no || x->o[0].n < 1) bfail(x, "Wait: missing option");
    SV *o0 = &x->o[0]; const char *m = o0->v[0];
    if(!strcasecmp(m, "press")) bpf(o, "%srt_wait_key();\n", I);
    else if(!strcasecmp(m, "until")){
      Buf c = {0}; for(int i = 1; i < o0->n; i++){ if(i > 1) bc(&c, ';'); bs(&c, o0->v[i]); }
      char *cs = btake(&c); char *e = bnums(cs); bpf(o, "%swhile(!(%s != 0)) rt_idle();\n", I, e); free(e); free(cs);
    } else {
      if(o0->n < 2) bfail(x, "Wait: missing value");
      char *v = bnums(o0->v[1]); double mul = (!strcasecmp(m, "s") || !strcasecmp(m, "sec")) ? 1000 : !strcasecmp(m, "us") ? 0.001 : 1;
      bpf(o, "%srt_wait_ms((%s) * %.17g);\n", I, v, mul); free(v);
    }
    break;
  }
  case K_port: case K_ram: case K_cpu: case K_irq: bhw(x, o, I); break;
  case K_screen: bscr(x, o, I); break;
  case K_sound: {
    char *f = bopt(x, "freq", "440"), *m = bopt(x, "ms", "200"); bpf(o, "%srt_sound(%s, %s);\n", I, f, m); free(f); free(m); break;
  }
  case K_switch: {
    int k; char *v = bexs(x->a.n ? x->a.v[0] : "0", &k); int u = BG.uid++; Stmt *dflt = NULL; int first = 1;
    bpf(o, "%s{ %s sw%d = %s;\n", I, k == 's' ? "const char *" : "double", u, v); free(v);
    for(int i = 0; i < x->body.n; i++){
      Stmt *c = x->body.v[i]; if(c->kw == K_default){ dflt = c; continue; }
      if(c->kw != K_case) bfail(c, "Only Case(...) and Default are allowed directly inside a Switch");
      Buf cond = {0};
      for(int j = 0; j < c->a.n; j++){ int k2; char *w = bexs(c->a.v[j], &k2); if(k2 != k) bfail(c, "Case value has a different type than the Switch value"); if(j) bs(&cond, " || "); if(k == 's') bpf(&cond, "rt_streq(sw%d, %s)", u, w); else bpf(&cond, "sw%d == %s", u, w); free(w); }
      char *cs = btake(&cond); bpf(o, "%s  %sif(%s){\n", I, first ? "" : "else ", cs); free(cs); first = 0; bgs(&c->body, o, ind + 2); bpf(o, "%s  }\n", I);
    }
    if(dflt){ bpf(o, "%s  %s{\n", I, first ? "" : "else "); bgs(&dflt->body, o, ind + 2); bpf(o, "%s  }\n", I); }
    bpf(o, "%s}\n", I); break;
  }
  case K_on: {
    const char *nm = x->h.n > 1 ? x->h.v[1] : "";
    char *hn = bsf("h_%d", BG.nh++);
    BC *sv = BG.c; BC hc; memset(&hc, 0, sizeof hc); BG.c = &hc;
    Buf hb = {0}; bgs(&x->body, &hb, 1); char *body = btake(&hb); Buf dd = {0};
    for(int v = 0; v < hc.nv; v++) bdecl(&dd, &hc.v[v], "l");
    bpf(&BG.proto, "static void %s(void);\n", hn);
    bpf(&BG.funcs, "static void %s(void){\n%s%s}\n", hn, dd.s ? dd.s : "", body);
    BG.c = sv; free(body);
    if(!strcasecmp(nm, "key") || !strcasecmp(nm, "mouse")){
      const char *sub = x->no && x->o[0].n == 1 ? x->o[0].v[0] : ""; char *q = bq(sub);
      bpf(o, "%srt_on_%s(%s, %s);\n", I, !strcasecmp(nm, "key") ? "key" : "mouse", q, hn); free(q);
    } else if(!strcasecmp(nm, "timer")){ char *ms = bopt(x, "every", "1000"); bpf(o, "%srt_on_timer(rt_L(%s), %s);\n", I, ms, hn); free(ms); }
    else bfail(x, "On:%s is not supported in bare mode (use Key, Mouse or Timer)", nm);
    break;
  }
  default: {
    char *l = lowerdup(x->h.v[0]);
    bfail(x, "%s is not supported by the bare-metal compiler (it needs an operating system: files, network, windows, tasks...). Supported: Var Set Print If While Repeat For Loop Switch Def Call Return Wait Port Ram Cpu Irq Screen Sound On:Key On:Mouse On:Timer Stop Panic", l);
  }
  }
}
static void bgs(SL *l, Buf *o, int ind){ for(int i = 0; i < l->n; i++) bgs1(l->v[i], o, ind); }
/* pre-scan: every Var outside Def/On bodies is a global */
static void bscan(SL *l){
  for(int i = 0; i < l->n; i++){
    Stmt *x = l->v[i];
    if(x->kw == K_def){ if(x->h.n < 2) bfail(x, "Def needs a name"); if(bfn(x->h.v[1])) bfail(x, "Function defined twice: %s", x->h.v[1]);
      if(BG.nfn == BG.fcap){ BG.fcap = BG.fcap ? BG.fcap * 2 : 16; BG.fn = xr(BG.fn, BG.fcap * sizeof(BF)); }
      BG.fn[BG.nfn].n = xs(x->h.v[1]); BG.fn[BG.nfn++].np = x->a.n; continue; }
  }
}
static void bgscan(SL *l, Buf *init){
  for(int i = 0; i < l->n; i++){
    Stmt *x = l->v[i];
    if(x->kw == K_def || x->kw == K_on) continue;
    BX = x;
    if(x->kw == K_var && !bfind(x->h.v[x->h.n - 1])){
      Buf tmp = {0}; bvarstmt(x, &tmp, ""); free(tmp.s);      /* registers the global */
    }
    if(x->body.n) bgscan(&x->body, init);
    if(x->alt.n) bgscan(&x->alt, init);
  }
}
static void bdecl(Buf *o, BV *v, const char *pfx){
  const char *st = pfx[0] == 'g' ? "static " : "";
  if(v->ty == 6) bpf(o, "%schar %s_%s[256]%s;\n", st, pfx, v->n, st[0] ? "" : " = {0}");
  else if(v->arr) bpf(o, "%s%s %s_%s[%d]%s;\n", st, BCT[v->ty], pfx, v->n, v->len, st[0] ? "" : " = {0}");
  else bpf(o, "%s%s %s_%s%s;\n", st, BCT[v->ty], pfx, v->n, st[0] ? "" : " = 0");
}
static int bare_emit(const char *file, const char *text, Buf *out, int hosted){
  DV E = {0}, W = {0}; SL nodes; memset(&nodes, 0, sizeof nodes); ChkSt cs = {0};
  BG.file = (char *)file;
  if(!parse(text, file, &E, &W, &nodes)){ if(E.n) fprintf(stderr, "ERROR %s l.%d: %s\n", file, E.v[0].n, E.v[0].m); return 1; }
  chk(&nodes, &E, &W, &cs);
  if(E.n){ for(int i = 0; i < E.n && i < 10; i++) fprintf(stderr, "ERROR %s l.%d: %s\n", file, E.v[i].n, E.v[i].m); return 1; }
  for(int i = 0; i < nodes.n; i++) if(nodes.v[i]->lg > 0 && nodes.v[i]->kw >= 0){ /* only Log- code can run without an OS */
    bfail(nodes.v[i], "Bare-metal programs must be Log- (this line is Log+/Log++)"); }
  bscan(&nodes);
  Buf init = {0}; bgscan(&nodes, &init);
  /* functions */
  for(int i = 0; i < nodes.n; i++){
    Stmt *x = nodes.v[i]; if(x->kw != K_def) continue; BX = x;
    BC fc; memset(&fc, 0, sizeof fc); fc.isfn = 1; BG.c = &fc;
    for(int p = 0; p < x->a.n; p++) badd(&fc.v, &fc.nv, &fc.cap, x->a.v[p], 5, 0, 0);
    Buf hb = {0}; bgs(&x->body, &hb, 1);
    bpf(&BG.proto, "static double f_%s(", x->h.v[1]);
    bpf(&BG.funcs, "static double f_%s(", x->h.v[1]);
    for(int p = 0; p < x->a.n; p++){ bpf(&BG.proto, "%sdouble l_%s", p ? ", " : "", x->a.v[p]); bpf(&BG.funcs, "%sdouble l_%s", p ? ", " : "", x->a.v[p]); }
    if(!x->a.n){ bs(&BG.proto, "void"); bs(&BG.funcs, "void"); }
    bs(&BG.proto, ");\n"); bs(&BG.funcs, "){\n");
    for(int v = x->a.n; v < fc.nv; v++) bdecl(&BG.funcs, &fc.v[v], "l");
    char *body = btake(&hb); bs(&BG.funcs, body); bs(&BG.funcs, "  return 0.0;\n}\n"); free(body); BG.c = NULL;
  }
  /* main program (top level, minus Def) */
  BC mc; memset(&mc, 0, sizeof mc); mc.top = 1; BG.c = &mc; Buf mb = {0}; bgs(&nodes, &mb, 1);
  for(int v = 0; v < BG.ngv; v++) bdecl(&BG.glob, &BG.gv[v], "g");
  char *mbody = btake(&mb);
  bs(out, "/* generated by logl --bare from "); bs(out, file); bs(out, " */\n#include \"rt.h\"\n");
  bs(out, BG.glob.s ? BG.glob.s : ""); bs(out, BG.proto.s ? BG.proto.s : ""); bs(out, BG.funcs.s ? BG.funcs.s : "");
  bs(out, "void log_main(void){\n");
  bs(out, mbody); bs(out, "}\n"); (void)hosted;
  return 0;
}
/*BARE-END*/
/*BARE-RT-BEGIN*/
static const struct { const char *name; const char *data; } BARE_FILES[] = {
{"rt.h",
"/* rt.h - runtime for programs compiled by `logl --bare` (Log- -> C).  Freestanding: only stdint/stddef.\n"
"   The platform part (rt_kernel.c on bare metal, rt_host.c on Linux for testing) implements everything declared at the bottom. */\n"
"#ifndef LOGL_RT_H\n"
"#define LOGL_RT_H\n"
"#include <stdint.h>\n"
"#include <stddef.h>\n"
"\n"
"/* ---------------------------------------------------------------- numbers (same rules as the interpreter) */\n"
"void rt_panic(const char *msg) __attribute__((noreturn));\n"
"static inline long long rt_L(double d){ if(d != d) return 0; if(d > 9.2e18) d = 9.2e18; if(d < -9.2e18) d = -9.2e18; return (long long)d; }\n"
"static inline uint64_t rt_U(double d){ if(d != d || d <= 0) return d < 0 \? (uint64_t)(long long)rt_L(d) : 0; if(d >= 1.8446744073709552e19) return ~(uint64_t)0; if(d >= 9.2e18) return (uint64_t)(d - 9.2e18) + (uint64_t)9200000000000000000ULL; return (uint64_t)d; }\n"
"static inline int32_t rt_i32(long long x){ return (int32_t)(uint32_t)(unsigned long long)x; }\n"
"static inline double rt_floor(double x){ if(x != x || x >= 4.5e15 || x <= -4.5e15) return x; double t = (double)(long long)x; return t > x \? t - 1 : t; }\n"
"static inline double rt_ceil(double x){ double f = rt_floor(x); return f < x \? f + 1 : f; }\n"
"static inline double rt_trunc(double x){ return x < 0 \? rt_ceil(x) : rt_floor(x); }\n"
"static inline double rt_fmod(double a, double b){\n"
"  if(b == 0 || a != a || b != b) return 0.0 / 0.0 ;\n"
"  double q = rt_trunc(a / b); double r = a - q * b;\n"
"  if(r != r) return r; return r;\n"
"}\n"
"#if defined(__x86_64__) || defined(__i386__)\n"
"static inline double rt_sqrt(double x){ if(x < 0) return 0.0 / 0.0; double r; __asm__(\"sqrtsd %1, %0\" : \"=x\"(r) : \"x\"(x)); return r; }\n"
"#else   /* hosted test runtime on other CPUs (ARM64 CI ...): the compiler's builtin */\n"
"static inline double rt_sqrt(double x){ if(x < 0) return 0.0 / 0.0; return __builtin_sqrt(x); }\n"
"#endif\n"
"static inline double rt_pow(double a, double b){\n"
"  if(b == rt_floor(b) && b >= -1024 && b <= 1024){ int neg = b < 0; long long n = (long long)(neg \? -b : b); double r = 1, base = a; while(n){ if(n & 1) r *= base; base *= base; n >>= 1; } return neg \? 1 / r : r; }\n"
"  if(b == 0.5) return rt_sqrt(a);\n"
"  return 0.0 / 0.0;   /* general real exponents are not available without libm */\n"
"}\n"
"static inline double rt_bnot(double a){ return (double)rt_i32(~rt_L(a)); }\n"
"static inline double rt_band(double a, double b){ return (double)rt_i32(rt_L(a) & rt_L(b)); }\n"
"static inline double rt_bor(double a, double b){ return (double)rt_i32(rt_L(a) | rt_L(b)); }\n"
"static inline double rt_bxor(double a, double b){ return (double)rt_i32(rt_L(a) ^ rt_L(b)); }\n"
"static inline double rt_shl(double a, double b){ return (double)rt_i32((long long)((unsigned long long)rt_L(a) << (rt_L(b) & 31))); }\n"
"static inline double rt_shr(double a, double b){ return (double)(rt_i32(rt_L(a)) >> (rt_L(b) & 31)); }\n"
"static inline double rt_ushr(double a, double b){ return (double)((rt_L(a) & 0xFFFFFFFFLL) >> (rt_L(b) & 31)); }\n"
"static inline double rt_m_abs(double x){ return x < 0 \? -x : x; }\n"
"static inline double rt_m_floor(double x){ return rt_floor(x); }\n"
"static inline double rt_m_ceil(double x){ return rt_ceil(x); }\n"
"static inline double rt_m_trunc(double x){ return rt_trunc(x); }\n"
"static inline double rt_m_round(double x){ return rt_floor(x + 0.5); }\n"
"static inline double rt_m_sqrt(double x){ return rt_sqrt(x); }\n"
"static inline double rt_m_pow(double a, double b){ return rt_pow(a, b); }\n"
"static inline double rt_m_min(double a, double b){ return a < b \? a : b; }\n"
"static inline double rt_m_max(double a, double b){ return a > b \? a : b; }\n"
"static inline double rt_m_sign(double x){ return x > 0 \? 1 : x < 0 \? -1 : x; }\n"
"static inline double rt_m_clamp(double x, double lo, double hi){ return x < lo \? lo : x > hi \? hi : x; }\n"
"static inline double rt_m_fround(double x){ return (double)(float)x; }\n"
"static inline double rt_m_bit(double v, double n){ return (double)(((uint64_t)rt_L(v) >> (rt_L(n) & 63)) & 1); }\n"
"static inline double rt_m_lo32(double v){ return (double)(uint32_t)(uint64_t)rt_L(v); }\n"
"static inline double rt_m_hi32(double v){ return (double)(uint32_t)((uint64_t)rt_L(v) >> 32); }\n"
"static inline double rt_m_rol(double v, double n){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); int k = (int)rt_L(n) & 31; return (double)(uint32_t)((x << k) | (x >> ((32 - k) & 31))); }\n"
"static inline double rt_m_ror(double v, double n){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); int k = (int)rt_L(n) & 31; return (double)(uint32_t)((x >> k) | (x << ((32 - k) & 31))); }\n"
"static inline double rt_m_bswap(double v){ return (double)__builtin_bswap32((uint32_t)(uint64_t)rt_L(v)); }\n"
"static inline double rt_m_bswap16(double v){ uint64_t x = (uint64_t)rt_L(v); return (double)(uint16_t)(((x & 0xFF) << 8) | ((x >> 8) & 0xFF)); }\n"
"static inline double rt_m_popcount(double v){ uint64_t x = (uint64_t)rt_L(v); int n = 0; while(x){ x &= x - 1; n++; } return (double)n; }\n"
"static inline double rt_m_clz(double v){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); return x \? (double)__builtin_clz(x) : 32.0; }\n"
"static inline double rt_m_ctz(double v){ uint32_t x = (uint32_t)(uint64_t)rt_L(v); return x \? (double)__builtin_ctz(x) : 32.0; }\n"
"static inline double rt_m_wrap8(double v){ return (double)(uint8_t)rt_L(v); }\n"
"static inline double rt_m_wrap16(double v){ return (double)(uint16_t)rt_L(v); }\n"
"static inline double rt_m_wrap32(double v){ return (double)(uint32_t)rt_L(v); }\n"
"static inline double rt_m_sext8(double v){ return (double)(int8_t)rt_L(v); }\n"
"static inline double rt_m_sext16(double v){ return (double)(int16_t)rt_L(v); }\n"
"static inline double rt_m_sext32(double v){ return (double)(int32_t)rt_L(v); }\n"
"static uint64_t rt_rng = 88172645463325252ULL;\n"
"static inline double rt_m_random(void){ rt_rng ^= rt_rng << 13; rt_rng ^= rt_rng >> 7; rt_rng ^= rt_rng << 17; return (double)(rt_rng >> 11) / 9007199254740992.0; }\n"
"\n"
"/* ---------------------------------------------------------------- text */\n"
"static inline int rt_strlen(const char *s){ int n = 0; while(s[n]) n++; return n; }\n"
"static inline int rt_strcmp(const char *a, const char *b){ while(*a && *a == *b){ a++; b++; } return (unsigned char)*a - (unsigned char)*b; }\n"
"static inline int rt_streq(const char *a, const char *b){ return rt_strcmp(a, b) == 0; }\n"
"static inline void rt_scpy(char *d, int cap, const char *s){ int i = 0; while(s[i] && i < cap - 1){ d[i] = s[i]; i++; } d[i] = 0; }\n"
"#define SB_CAP 1024\n"
"static char rt_sb[SB_CAP]; static int rt_sbn;\n"
"static inline void sb_reset(void){ rt_sbn = 0; rt_sb[0] = 0; }\n"
"static inline void sb_c(char c){ if(rt_sbn < SB_CAP - 1){ rt_sb[rt_sbn++] = c; rt_sb[rt_sbn] = 0; } }\n"
"static inline void sb_s(const char *s){ while(*s) sb_c(*s++); }\n"
"static inline const char *sb_get(void){ return rt_sb; }\n"
"static inline void sb_b(double v){ sb_s(v != 0 \? \"true\" : \"false\"); }\n"
"static inline void sb_n(double v){\n"
"  if(v != v){ sb_s(\"NaN\"); return; }\n"
"  if(v > 9.2e18){ sb_s(\"Infinity\"); return; } if(v < -9.2e18){ sb_s(\"-Infinity\"); return; }\n"
"  if(v < 0){ sb_c('-'); v = -v; }\n"
"  unsigned long long ip = (unsigned long long)v; double fr = v - (double)ip;\n"
"  unsigned long long f9 = (unsigned long long)(fr * 1e9 + 0.5); if(f9 >= 1000000000ULL){ ip++; f9 = 0; }\n"
"  char t[24]; int n = 0; if(!ip) t[n++] = '0'; while(ip){ t[n++] = (char)('0' + ip % 10); ip /= 10; } while(n) sb_c(t[--n]);\n"
"  if(f9){ char d[9]; for(int i = 8; i >= 0; i--){ d[i] = (char)('0' + f9 % 10); f9 /= 10; } int e = 9; while(e > 0 && d[e - 1] == '0') e--; sb_c('.'); for(int i = 0; i < e; i++) sb_c(d[i]); }\n"
"}\n"
"static char rt_tmpb[8][SB_CAP]; static int rt_tmpi;\n"
"static inline char *rt_tmp(void){ rt_tmpi = (rt_tmpi + 1) & 7; return rt_tmpb[rt_tmpi]; }\n"
"static inline const char *rt_slice(const char *s, double a, double b, int hasb){\n"
"  long long len = rt_strlen(s), st = rt_L(a), en = hasb \? rt_L(b) : len;\n"
"  if(st < 0){ st += len; if(st < 0) st = 0; } if(st > len) st = len; if(en < 0){ en += len; if(en < 0) en = 0; } if(en > len) en = len; if(en < st) en = st;\n"
"  char *t = rt_tmp(); long long n = en - st; if(n > SB_CAP - 1) n = SB_CAP - 1; for(long long i = 0; i < n; i++) t[i] = s[st + i]; t[n] = 0; return t;\n"
"}\n"
"static inline double rt_charcode(const char *s, double i){ long long k = rt_L(i); if(k < 0 || k >= rt_strlen(s)) rt_panic(\"Index out of range\"); return (double)(unsigned char)s[k]; }\n"
"static inline double rt_indexof(const char *s, const char *t){ int n = rt_strlen(s), m = rt_strlen(t); for(int i = 0; i + m <= n; i++){ int j = 0; while(j < m && s[i + j] == t[j]) j++; if(j == m) return i; } return -1; }\n"
"static inline double rt_includes(const char *s, const char *t){ return rt_indexof(s, t) >= 0; }\n"
"static inline const char *rt_upper(const char *s){ char *t = rt_tmp(); int i = 0; for(; s[i] && i < SB_CAP - 1; i++) t[i] = (s[i] >= 'a' && s[i] <= 'z') \? (char)(s[i] - 32) : s[i]; t[i] = 0; return t; }\n"
"static inline const char *rt_lower(const char *s){ char *t = rt_tmp(); int i = 0; for(; s[i] && i < SB_CAP - 1; i++) t[i] = (s[i] >= 'A' && s[i] <= 'Z') \? (char)(s[i] + 32) : s[i]; t[i] = 0; return t; }\n"
"static inline const char *rt_trim(const char *s){ int a = 0, b = rt_strlen(s); while(a < b && (s[a] == ' ' || s[a] == '\\t' || s[a] == '\\n' || s[a] == '\\r')) a++; while(b > a && (s[b - 1] == ' ' || s[b - 1] == '\\t' || s[b - 1] == '\\n' || s[b - 1] == '\\r')) b--; return rt_slice(s, a, b, 1); }\n"
"static inline const char *rt_ctext(const uint32_t r[4]){ char *t = rt_tmp(); for(int i = 0; i < 16; i++){ unsigned char c = (unsigned char)(r[i / 4] >> (8 * (i % 4))); t[i] = (c >= 32 && c < 127) \? (char)c : '.'; } t[16] = 0; return t; }\n"
"#define RT_IX(i, n) rt_ix(rt_L(i), (n))\n"
"#define RT_RGB(r, g, b) ((((uint32_t)rt_L(r) & 255) << 16) | (((uint32_t)rt_L(g) & 255) << 8) | ((uint32_t)rt_L(b) & 255))\n"
"\n"
"/* ---------------------------------------------------------------- platform part */\n"
"void rt_putc(char c);\n"
"static inline void sb_print(void){ for(int i = 0; rt_sb[i]; i++) rt_putc(rt_sb[i]); rt_putc('\\n'); }\n"
"void rt_panic(const char *msg) __attribute__((noreturn));\n"
"void rt_stop(void) __attribute__((noreturn));\n"
"static inline int rt_ix(long long i, int n){ if(i < 0 || i >= n) rt_panic(\"Index out of range\"); return (int)i; }\n"
"uint32_t rt_in8(long long p); uint32_t rt_in16(long long p); uint32_t rt_in32(long long p);\n"
"void rt_out8(long long p, long long v); void rt_out16(long long p, long long v); void rt_out32(long long p, long long v);\n"
"double rt_ram_r(long long addr, int size); void rt_ram_w(long long addr, int size, uint64_t v);\n"
"long long rt_alloc(long long n); void rt_free(long long addr); void rt_copy(long long dst, long long src, long long n);\n"
"void rt_cpu_halt(void); void rt_poweroff(void) __attribute__((noreturn)); void rt_reset(void) __attribute__((noreturn)); uint64_t rt_tick(void); void rt_cpuid(long long leaf, long long sub, uint32_t r[4]); const char *rt_vendor(uint32_t r[4]);\n"
"void rt_irq_enable(int on); void rt_irq_set(long long n, void (*fn)(void)); void rt_irq_raise(long long n); void rt_irq_timer(long long n, long long ms);\n"
"void rt_res(long long w, long long h); void rt_clear(uint32_t c); void rt_pixel(long long x, long long y, uint32_t c);\n"
"void rt_rect(long long x, long long y, long long w, long long h, uint32_t c, int line); void rt_line(long long x0, long long y0, long long x1, long long y1, uint32_t c);\n"
"void rt_circle(long long x, long long y, long long r, uint32_t c, int fill); void rt_text(long long x, long long y, const char *s, uint32_t c, long long size); void rt_present(void);\n"
"void rt_on_key(const char *sub, void (*fn)(void)); void rt_on_mouse(const char *sub, void (*fn)(void)); void rt_on_timer(long long ms, void (*fn)(void));\n"
"void rt_idle(void); void rt_wait_ms(double ms); void rt_wait_key(void); void rt_sound(double freq, double ms);\n"
"extern double rt_mx, rt_my, rt_mb; extern char rt_key[16]; double rt_keydown(const char *name);\n"
"void log_main(void);\n"
"#endif\n"},
{"rt_kernel.c",
"/* rt_kernel.c - bare-metal runtime (x86-64) for programs compiled by `logl --bare`.\n"
"   Serial COM1 + console (VGA text or framebuffer), PIC/PIT, PS/2 keyboard and mouse, heap, software canvas, event loop. */\n"
"#include \"rt.h\"\n"
"#include \"font.h\"\n"
"\n"
"extern char _end[];\n"
"extern void *isr_table[256];\n"
"void *memset(void *d, int c, size_t n){ void *r = d; __asm__ volatile(\"rep stosb\" : \"+D\"(d), \"+c\"(n) : \"a\"(c) : \"memory\"); return r; }\n"
"void *memcpy(void *d, const void *s, size_t n){ void *r = d; __asm__ volatile(\"rep movsb\" : \"+D\"(d), \"+S\"(s), \"+c\"(n) : : \"memory\"); return r; }\n"
"void *memmove(void *d, const void *s, size_t n){\n"
"  if((uintptr_t)d <= (uintptr_t)s || (uintptr_t)d >= (uintptr_t)s + n) return memcpy(d, s, n);\n"
"  unsigned char *dd = (unsigned char *)d + n; const unsigned char *ss = (const unsigned char *)s + n; while(n--) *--dd = *--ss; return d;\n"
"}\n"
"int memcmp(const void *a, const void *b, size_t n){ const unsigned char *x = a, *y = b; while(n--){ if(*x != *y) return *x - *y; x++; y++; } return 0; }\n"
"\n"
"static inline void outb(uint16_t p, uint8_t v){ __asm__ volatile(\"outb %0,%1\" : : \"a\"(v), \"Nd\"(p)); }\n"
"static inline void outw(uint16_t p, uint16_t v){ __asm__ volatile(\"outw %0,%1\" : : \"a\"(v), \"Nd\"(p)); }\n"
"static inline void outl(uint16_t p, uint32_t v){ __asm__ volatile(\"outl %0,%1\" : : \"a\"(v), \"Nd\"(p)); }\n"
"static inline uint8_t inb(uint16_t p){ uint8_t v; __asm__ volatile(\"inb %1,%0\" : \"=a\"(v) : \"Nd\"(p)); return v; }\n"
"static inline uint16_t inw(uint16_t p){ uint16_t v; __asm__ volatile(\"inw %1,%0\" : \"=a\"(v) : \"Nd\"(p)); return v; }\n"
"static inline uint32_t inl(uint16_t p){ uint32_t v; __asm__ volatile(\"inl %1,%0\" : \"=a\"(v) : \"Nd\"(p)); return v; }\n"
"uint32_t rt_in8(long long p){ return inb((uint16_t)p); } uint32_t rt_in16(long long p){ return inw((uint16_t)p); } uint32_t rt_in32(long long p){ return inl((uint16_t)p); }\n"
"void rt_out8(long long p, long long v){ outb((uint16_t)p, (uint8_t)v); } void rt_out16(long long p, long long v){ outw((uint16_t)p, (uint16_t)v); } void rt_out32(long long p, long long v){ outl((uint16_t)p, (uint32_t)v); }\n"
"static inline void io_wait(void){ outb(0x80, 0); }\n"
"\n"
"/* ---------------------------------------------------------------- serial (COM1) */\n"
"static void ser_init(void){ outb(0x3F9, 0); outb(0x3FB, 0x80); outb(0x3F8, 1); outb(0x3F9, 0); outb(0x3FB, 3); outb(0x3FA, 0xC7); outb(0x3FC, 0x0B); }\n"
"static void ser_put(char c){ for(int i = 0; i < 100000 && !(inb(0x3FD) & 0x20); i++) ; outb(0x3F8, (uint8_t)c); }\n"
"\n"
"/* ---------------------------------------------------------------- video: framebuffer, BGA, VGA text */\n"
"static uint8_t *fb; static uint32_t fb_w, fb_h, fb_pitch; static int fb_ok;\n"
"static uint16_t *vga = (uint16_t *)0xB8000; static int vx, vy;\n"
"static int con_fb = 1;                     /* console draws on the framebuffer until the program takes the screen */\n"
"static int cx, cy;                         /* console cursor (cells) */\n"
"static uint32_t pci_rd(int b, int d, int f, int o){ outl(0xCF8, 0x80000000u | (uint32_t)(b << 16) | (uint32_t)(d << 11) | (uint32_t)(f << 8) | (uint32_t)(o & 0xFC)); return inl(0xCFC); }\n"
"static uint32_t bga_base;\n"
"static void bga_w(int i, int v){ outw(0x1CE, (uint16_t)i); outw(0x1CF, (uint16_t)v); }\n"
"static int bga_find(void){\n"
"  for(int b = 0; b < 4; b++) for(int d = 0; d < 32; d++){\n"
"    uint32_t id = pci_rd(b, d, 0, 0); if(id == 0xFFFFFFFFu) continue;\n"
"    if(id == 0x11111234u || id == 0xBEEF80EEu){ bga_base = pci_rd(b, d, 0, 0x10) & ~0xFu; return bga_base != 0; }\n"
"  }\n"
"  return 0;\n"
"}\n"
"static int bga_mode(int w, int h){\n"
"  if(!bga_base) return 0; outw(0x1CE, 0); if((inw(0x1CF) & 0xFFF0) != 0xB0C0) return 0;\n"
"  bga_w(4, 0); bga_w(1, w); bga_w(2, h); bga_w(3, 32); bga_w(6, w); bga_w(7, h); bga_w(8, 0); bga_w(9, 0); bga_w(4, 0x41);\n"
"  fb = (uint8_t *)(uintptr_t)bga_base; fb_w = (uint32_t)w; fb_h = (uint32_t)h; fb_pitch = (uint32_t)w * 4; fb_ok = 1; return 1;\n"
"}\n"
"static void fb_fill(uint32_t c){ for(uint32_t y = 0; y < fb_h; y++){ uint32_t *r = (uint32_t *)(fb + (size_t)y * fb_pitch); for(uint32_t x = 0; x < fb_w; x++) r[x] = c; } }\n"
"static void fb_glyph(uint32_t x, uint32_t y, unsigned ch, uint32_t c, uint32_t bg, int sc){\n"
"  if(ch < 0x20 || ch > 0xFF || (ch >= 0x7F && ch < 0xA0)) ch = '\?'; const unsigned char *g = NW_FONT[ch - 0x20];\n"
"  for(int j = 0; j < 16; j++) for(int i = 0; i < 8; i++){\n"
"    uint32_t col = (g[j] & (0x80 >> i)) \? c : bg;\n"
"    for(int a = 0; a < sc; a++) for(int b = 0; b < sc; b++){ uint32_t xx = x + (uint32_t)(i * sc + b), yy = y + (uint32_t)(j * sc + a); if(xx < fb_w && yy < fb_h) *(uint32_t *)(fb + (size_t)yy * fb_pitch + xx * 4) = col; }\n"
"  }\n"
"}\n"
"static void con_scroll_fb(void){\n"
"  uint32_t rows = fb_h / 16 * 16; memmove(fb, fb + (size_t)16 * fb_pitch, (size_t)(rows - 16) * fb_pitch);\n"
"  for(uint32_t y = rows - 16; y < rows; y++){ uint32_t *r = (uint32_t *)(fb + (size_t)y * fb_pitch); for(uint32_t x = 0; x < fb_w; x++) r[x] = 0; }\n"
"}\n"
"static void con_put(char c){\n"
"  if(con_fb && fb_ok){\n"
"    uint32_t cols = fb_w / 8, rows = fb_h / 16;\n"
"    if(c == '\\n'){ cx = 0; cy++; } else if(c == '\\r') cx = 0; else if(c == '\\b'){ if(cx) cx--; fb_glyph((uint32_t)cx * 8, (uint32_t)cy * 16, ' ', 0, 0, 1); }\n"
"    else { if((uint32_t)cx >= cols){ cx = 0; cy++; } if((uint32_t)cy >= rows){ con_scroll_fb(); cy = (int)rows - 1; } fb_glyph((uint32_t)cx * 8, (uint32_t)cy * 16, (unsigned char)c, 0xE0E0E0, 0, 1); cx++; }\n"
"    if((uint32_t)cy >= rows){ con_scroll_fb(); cy = (int)rows - 1; }\n"
"  } else if(!fb_ok){\n"
"    if(c == '\\n'){ vx = 0; vy++; } else if(c == '\\r') vx = 0; else if(c == '\\b'){ if(vx) vx--; vga[vy * 80 + vx] = 0x0720; }\n"
"    else { if(vx >= 80){ vx = 0; vy++; } if(vy >= 25){ memmove(vga, vga + 80, 24 * 80 * 2); for(int i = 0; i < 80; i++) vga[24 * 80 + i] = 0x0720; vy = 24; } vga[vy * 80 + vx] = (uint16_t)(0x0700 | (unsigned char)c); vx++; }\n"
"    if(vy >= 25){ memmove(vga, vga + 80, 24 * 80 * 2); for(int i = 0; i < 80; i++) vga[24 * 80 + i] = 0x0720; vy = 24; }\n"
"  }\n"
"}\n"
"void rt_putc(char c){ if(c == '\\n') ser_put('\\r'); ser_put(c); con_put(c); }\n"
"static void puts_(const char *s){ while(*s) rt_putc(*s++); }\n"
"\n"
"/* ---------------------------------------------------------------- stop / panic / power */\n"
"static void halt_forever(void) __attribute__((noreturn));\n"
"static void halt_forever(void){ for(;;) __asm__ volatile(\"cli; hlt\"); }\n"
"void rt_poweroff(void) __attribute__((noreturn));\n"
"void rt_poweroff(void){ outw(0x604, 0x2000); outw(0xB004, 0x2000); outw(0x4004, 0x3400); outw(0x600, 0x2001); halt_forever(); }\n"
"void rt_reset(void) __attribute__((noreturn));\n"
"void rt_reset(void){ __asm__ volatile(\"cli\"); for(int i = 0; i < 100000; i++){ if(!(inb(0x64) & 2)) break; } outb(0x64, 0xFE); halt_forever(); }\n"
"void rt_stop(void){ puts_(\"[stop]\\n\"); rt_poweroff(); }\n"
"void rt_panic(const char *m){ __asm__ volatile(\"cli\"); puts_(\"\\nPANIC: \"); puts_(m); puts_(\"\\n\"); halt_forever(); }\n"
"static void hex_(uint64_t v){ char t[19]; t[0] = '0'; t[1] = 'x'; for(int i = 0; i < 16; i++) t[2 + i] = \"0123456789abcdef\"[(v >> (60 - 4 * i)) & 15]; t[18] = 0; puts_(t); }\n"
"\n"
"/* ---------------------------------------------------------------- heap */\n"
"typedef struct HB { size_t size; int free; } HB;\n"
"static uintptr_t heap_lo, heap_hi;\n"
"static void heap_init(uintptr_t lo, uintptr_t hi){ heap_lo = (lo + 4095) & ~(uintptr_t)4095; heap_hi = hi & ~(uintptr_t)15; HB *b = (HB *)heap_lo; b->size = heap_hi - heap_lo - sizeof(HB); b->free = 1; }\n"
"static void *kalloc(size_t n){\n"
"  n = (n + 15) & ~(size_t)15; if(!n) n = 16;\n"
"  for(uintptr_t p = heap_lo; p + sizeof(HB) <= heap_hi; ){\n"
"    HB *b = (HB *)p;\n"
"    if(b->free && b->size >= n){\n"
"      if(b->size >= n + sizeof(HB) + 16){ HB *r = (HB *)(p + sizeof(HB) + n); r->size = b->size - n - sizeof(HB); r->free = 1; b->size = n; }\n"
"      b->free = 0; return (void *)(p + sizeof(HB));\n"
"    }\n"
"    p += sizeof(HB) + b->size;\n"
"  }\n"
"  return 0;\n"
"}\n"
"static void kfree(void *q){\n"
"  if(!q) return; HB *b = (HB *)((uintptr_t)q - sizeof(HB)); b->free = 1;\n"
"  for(uintptr_t p = heap_lo; p + sizeof(HB) <= heap_hi; ){   /* merge neighbours */\n"
"    HB *x = (HB *)p; uintptr_t nx = p + sizeof(HB) + x->size;\n"
"    if(x->free && nx + sizeof(HB) <= heap_hi && ((HB *)nx)->free){ x->size += sizeof(HB) + ((HB *)nx)->size; continue; }\n"
"    p = nx;\n"
"  }\n"
"}\n"
"long long rt_alloc(long long n){ if(n <= 0) rt_panic(\"Ram:Alloc: invalid Size\"); void *p = kalloc((size_t)n); if(!p) rt_panic(\"Ram:Alloc: out of memory\"); memset(p, 0, (size_t)n); return (long long)(uintptr_t)p; }\n"
"void rt_free(long long a){ kfree((void *)(uintptr_t)a); }\n"
"void rt_copy(long long d, long long s, long long n){ memmove((void *)(uintptr_t)d, (void *)(uintptr_t)s, (size_t)n); }\n"
"double rt_ram_r(long long a, int n){\n"
"  volatile void *p = (volatile void *)(uintptr_t)a;\n"
"  switch(n){ case 1: return (double)*(volatile uint8_t *)p; case 2: return (double)*(volatile uint16_t *)p; case 4: return (double)*(volatile uint32_t *)p; case 8: return (double)*(volatile uint64_t *)p; }\n"
"  rt_panic(\"Ram: Size must be 1, 2, 4 or 8\");\n"
"}\n"
"void rt_ram_w(long long a, int n, uint64_t v){\n"
"  volatile void *p = (volatile void *)(uintptr_t)a;\n"
"  switch(n){ case 1: *(volatile uint8_t *)p = (uint8_t)v; return; case 2: *(volatile uint16_t *)p = (uint16_t)v; return; case 4: *(volatile uint32_t *)p = (uint32_t)v; return; case 8: *(volatile uint64_t *)p = v; return; }\n"
"  rt_panic(\"Ram: Size must be 1, 2, 4 or 8\");\n"
"}\n"
"\n"
"/* ---------------------------------------------------------------- CPU */\n"
"void rt_cpu_halt(void){ __asm__ volatile(\"hlt\"); }\n"
"uint64_t rt_tick(void){ uint32_t lo, hi; __asm__ volatile(\"rdtsc\" : \"=a\"(lo), \"=d\"(hi)); return ((uint64_t)hi << 32) | lo; }\n"
"void rt_cpuid(long long leaf, long long sub, uint32_t r[4]){ __asm__ volatile(\"cpuid\" : \"=a\"(r[0]), \"=b\"(r[1]), \"=c\"(r[2]), \"=d\"(r[3]) : \"a\"((uint32_t)leaf), \"c\"((uint32_t)sub)); }\n"
"const char *rt_vendor(uint32_t r[4]){ static char v[13]; uint32_t w[3] = {r[1], r[3], r[2]}; for(int i = 0; i < 12; i++) v[i] = (char)(w[i / 4] >> (8 * (i % 4))); v[12] = 0; return v; }\n"
"\n"
"/* ---------------------------------------------------------------- interrupts */\n"
"typedef struct { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rbx, rdx, rcx, rax, vec, err, rip, cs, rflags, rsp, ss; } Frame;\n"
"typedef struct { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, zero; } __attribute__((packed)) Gate;\n"
"static Gate idt[256];\n"
"static void (*ufn[256])(void); static uint8_t upend[256]; static int uon = 1, upending;\n"
"static volatile uint64_t ticks_ms, beep_end;\n"
"static uint32_t tperiod[256], tcount[256]; static int ntm;\n"
"static void pic_init(void){\n"
"  outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait(); outb(0x21, 0x20); io_wait(); outb(0xA1, 0x28); io_wait();\n"
"  outb(0x21, 4); io_wait(); outb(0xA1, 2); io_wait(); outb(0x21, 1); io_wait(); outb(0xA1, 1); io_wait(); outb(0x21, 0xF8); outb(0xA1, 0xEF);   /* IRQ0 timer, IRQ1 keyboard, IRQ2 cascade, IRQ12 mouse */\n"
"}\n"
"static void idt_init(void){\n"
"  for(int i = 0; i < 256; i++){ uint64_t a = (uint64_t)(uintptr_t)isr_table[i]; idt[i].lo = (uint16_t)a; idt[i].sel = 8; idt[i].ist = 0; idt[i].attr = 0x8E; idt[i].mid = (uint16_t)(a >> 16); idt[i].hi = (uint32_t)(a >> 32); idt[i].zero = 0; }\n"
"  struct { uint16_t l; uint64_t b; } __attribute__((packed)) p = { sizeof idt - 1, (uint64_t)(uintptr_t)idt };\n"
"  __asm__ volatile(\"lidt %0\" : : \"m\"(p));\n"
"}\n"
"static void pit_init(void){ uint16_t d = 1193; outb(0x43, 0x34); outb(0x40, (uint8_t)d); outb(0x40, (uint8_t)(d >> 8)); }   /* ~1000 Hz */\n"
"static void kbd_irq(void); static void mouse_irq(void);\n"
"static void call_user(int v){ if(!ufn[v]) return; if(!uon){ upend[v] = 1; upending = 1; return; } ufn[v](); }\n"
"/* diagnostics printer: raw port writes only, no calls into the console code, so it works even if the rest is broken */\n"
"static void dg_c(char c){ __asm__ volatile(\"outb %0,%1\" : : \"a\"(c), \"Nd\"((uint16_t)0x3F8)); for(volatile int w = 0; w < 2000; w++){} }\n"
"static void dg_s(const char *s){ while(*s) dg_c(*s++); }\n"
"static void dg_x(uint64_t v){ dg_c('0'); dg_c('x'); for(int i = 60; i >= 0; i -= 4) dg_c(\"0123456789abcdef\"[(v >> i) & 15]); }\n"
"static volatile int dg_nest;\n"
"void isr_dispatch(Frame *f){\n"
"  int v = (int)f->vec;\n"
"  if(v < 32){\n"
"    if(ufn[v]){ ufn[v](); return; }\n"
"    dg_nest++;\n"
"    if(dg_nest > 2){ dg_s(\"\\n!NEST>2 halt\\n\"); halt_forever(); }\n"
"    dg_s(\"\\nEXC\"); dg_c((char)('0' + v / 10)); dg_c((char)('0' + v % 10)); dg_s(\" nest=\"); dg_c((char)('0' + dg_nest));\n"
"    dg_s(\" rip=\"); dg_x(f->rip); dg_s(\" err=\"); dg_x(f->err); dg_s(\" rsp=\"); dg_x(f->rsp);\n"
"    { uint64_t c; __asm__ volatile(\"mov %%cr0,%0\" : \"=r\"(c)); dg_s(\" cr0=\"); dg_x(c); __asm__ volatile(\"mov %%cr4,%0\" : \"=r\"(c)); dg_s(\" cr4=\"); dg_x(c); }\n"
"    dg_s(\"\\ncode:\"); for(int i = -2; i < 12; i++){ unsigned char b = *(volatile unsigned char *)(uintptr_t)(f->rip + (uint64_t)(int64_t)i); dg_c(' '); dg_c(\"0123456789abcdef\"[b >> 4]); dg_c(\"0123456789abcdef\"[b & 15]); } dg_c('\\n');\n"
"    if(v == 14){ uint64_t cr2; __asm__ volatile(\"mov %%cr2,%0\" : \"=r\"(cr2)); dg_s(\"cr2=\"); dg_x(cr2); dg_c('\\n'); }\n"
"    halt_forever();\n"
"  }\n"
"  if(v == 32){\n"
"    ticks_ms++; if(beep_end && ticks_ms >= beep_end){ beep_end = 0; outb(0x61, inb(0x61) & 0xFC); }\n"
"    if(ntm) for(int i = 0; i < 256; i++) if(tperiod[i] && ++tcount[i] >= tperiod[i]){ tcount[i] = 0; call_user(i); }\n"
"  } else if(v == 33) kbd_irq(); else if(v == 44) mouse_irq();\n"
"  if(v >= 32 && v < 48){ if(v >= 40) outb(0xA0, 0x20); outb(0x20, 0x20); }\n"
"  if(v != 32) call_user(v);          /* vector 32 is reserved for Irq:Timer (handled above) */\n"
"}\n"
"void rt_irq_enable(int on){ uon = on; if(on && upending){ upending = 0; for(int i = 0; i < 256; i++) if(upend[i]){ upend[i] = 0; if(ufn[i]) ufn[i](); } } }\n"
"void rt_irq_set(long long n, void (*fn)(void)){ if(n < 0 || n > 255) rt_panic(\"Irq: N must be between 0 and 255\"); ufn[n] = fn; if(!fn){ if(tperiod[n]){ tperiod[n] = 0; ntm--; } } }\n"
"void rt_irq_raise(long long n){ if(n < 0 || n > 255) rt_panic(\"Irq: N must be between 0 and 255\"); call_user((int)n); }\n"
"void rt_irq_timer(long long n, long long ms){\n"
"  if(n < 0 || n > 255) rt_panic(\"Irq: N must be between 0 and 255\");\n"
"  if(ms <= 0){ if(tperiod[n]){ tperiod[n] = 0; ntm--; } return; }\n"
"  if(!tperiod[n]) ntm++; tperiod[n] = (uint32_t)ms; tcount[n] = 0;\n"
"}\n"
"\n"
"/* ---------------------------------------------------------------- keyboard + mouse */\n"
"double rt_mx, rt_my, rt_mb; char rt_key[16];\n"
"typedef struct { char key[16]; int down; } KEv; typedef struct { int kind; int x, y, b; } MEv;\n"
"static KEv kq[64]; static volatile int kqh, kqt; static MEv mq[64]; static volatile int mqh, mqt;\n"
"static const char *const SC[128] = {0,\"Escape\",\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\",\"8\",\"9\",\"0\",\"-\",\"=\",\"Backspace\",\"Tab\",\"q\",\"w\",\"e\",\"r\",\"t\",\"y\",\"u\",\"i\",\"o\",\"p\",\"[\",\"]\",\"Enter\",\"Control\",\"a\",\"s\",\"d\",\"f\",\"g\",\"h\",\"j\",\"k\",\"l\",\";\",\"'\",\"`\",\"Shift\",\"\\\\\",\"z\",\"x\",\"c\",\"v\",\"b\",\"n\",\"m\",\",\",\".\",\"/\",\"Shift\",\"*\",\"Alt\",\" \",\"CapsLock\",\"F1\",\"F2\",\"F3\",\"F4\",\"F5\",\"F6\",\"F7\",\"F8\",\"F9\",\"F10\",\"NumLock\",\"ScrollLock\",\"Home\",\"ArrowUp\",\"PageUp\",\"-\",\"ArrowLeft\",\"5\",\"ArrowRight\",\"+\",\"End\",\"ArrowDown\",\"PageDown\",\"Insert\",\"Delete\",0,0,0,\"F11\",\"F12\"};\n"
"static const char SHF[] = \"!@#$%^&*()\";\n"
"static int shift_, ext_, caps_;\n"
"static void (*kbd_hook)(const char *, int);   /* OS mode: F12 = stop the program, Ctrl+Alt+Del = reboot */\n"
"static void kpush(const char *k, int down){ if(kbd_hook) kbd_hook(k, down); int n = (kqt + 1) & 63; if(n == kqh) return; int i = 0; while(k[i] && i < 15){ kq[kqt].key[i] = k[i]; i++; } kq[kqt].key[i] = 0; kq[kqt].down = down; __asm__ volatile(\"\" : : : \"memory\"); kqt = n; }\n"
"static void kbd_byte(uint8_t s){\n"
"  if(s == 0xE0){ ext_ = 1; return; }\n"
"  int down = !(s & 0x80); int code = s & 0x7F; const char *k = code < 128 \? SC[code] : 0;\n"
"  if(ext_){\n"
"    ext_ = 0;\n"
"    switch(code){ case 0x48: k = \"ArrowUp\"; break; case 0x50: k = \"ArrowDown\"; break; case 0x4B: k = \"ArrowLeft\"; break; case 0x4D: k = \"ArrowRight\"; break;\n"
"      case 0x47: k = \"Home\"; break; case 0x4F: k = \"End\"; break; case 0x49: k = \"PageUp\"; break; case 0x51: k = \"PageDown\"; break; case 0x52: k = \"Insert\"; break; case 0x53: k = \"Delete\"; break;\n"
"      case 0x1C: k = \"Enter\"; break; case 0x1D: k = \"Control\"; break; case 0x38: k = \"Alt\"; break; case 0x35: k = \"/\"; break; default: k = 0; }\n"
"  }\n"
"  if(!k) return;\n"
"  if(k[0] == 'S' && k[1] == 'h'){ shift_ = down; kpush(\"Shift\", down); return; }\n"
"  if(k[0] == 'C' && k[1] == 'a' && down){ caps_ = !caps_; }\n"
"  char t[2] = {k[0], 0};\n"
"  if(k[1] == 0){\n"
"    if(k[0] >= 'a' && k[0] <= 'z'){ if(shift_ ^ caps_) t[0] = (char)(k[0] - 32); }\n"
"    else if(shift_){\n"
"      if(k[0] >= '1' && k[0] <= '0' + 9) t[0] = SHF[k[0] - '1']; else if(k[0] == '0') t[0] = ')';\n"
"      else switch(k[0]){ case '-': t[0] = '_'; break; case '=': t[0] = '+'; break; case '[': t[0] = '{'; break; case ']': t[0] = '}'; break; case ';': t[0] = ':'; break; case '\\'': t[0] = '\"'; break; case '`': t[0] = '~'; break; case '\\\\': t[0] = '|'; break; case ',': t[0] = '<'; break; case '.': t[0] = '>'; break; case '/': t[0] = '\?'; break; }\n"
"    }\n"
"    kpush(t, down);\n"
"  } else kpush(k, down);\n"
"}\n"
"static int m_state, m_b0, m_dx; static int mdirty_x, mdirty_y;\n"
"static void mpush(int kind, int b){ int n = (mqt + 1) & 63; if(n == mqh) return; mq[mqt].kind = kind; mq[mqt].x = (int)rt_mx; mq[mqt].y = (int)rt_my; mq[mqt].b = b; __asm__ volatile(\"\" : : : \"memory\"); mqt = n; }\n"
"static int cvw = 0, cvh = 0;\n"
"static void mouse_byte(uint8_t d){\n"
"  { static uint64_t last; if(m_state && ticks_ms - last > 40) m_state = 0; last = ticks_ms; }   /* lost byte: resynchronise on the next packet */\n"
"  if(m_state == 0){ if(!(d & 8) || (d & 0xC0)) return; m_b0 = d; m_state = 1; return; }\n"
"  if(m_state == 1){ m_dx = (int8_t)d; m_state = 2; return; }\n"
"  m_state = 0; int dy = (int8_t)d; int dx = m_dx; if(m_b0 & 0x40) dx = 0; if(m_b0 & 0x80) dy = 0;\n"
"  int ox = (int)rt_mx, oy = (int)rt_my; int w = cvw \? cvw : (int)fb_w, h = cvh \? cvh : (int)fb_h;\n"
"  rt_mx += dx; rt_my -= dy; if(rt_mx < 0) rt_mx = 0; if(rt_my < 0) rt_my = 0; if(rt_mx > w - 1) rt_mx = w - 1; if(rt_my > h - 1) rt_my = h - 1;\n"
"  if((int)rt_mx != ox || (int)rt_my != oy) mpush(0, 0);\n"
"  static int pb; int nb = m_b0 & 7; if(nb != pb){ for(int k = 0; k < 3; k++){ int bit = 1 << k; if((nb ^ pb) & bit) mpush((nb & bit) \? 1 : 2, k == 0 \? 1 : k == 1 \? 2 : 3); } pb = nb; }   /* b: 1 left, 2 right, 3 middle (on release too) */\n"
"  (void)mdirty_x; (void)mdirty_y;\n"
"}\n"
"/* both IRQ 1 and IRQ 12 read the same controller: take every pending byte and route it by the \"aux\" status bit (a mouse byte read by the\n"
"   keyboard handler, or the reverse, was what made the pointer jump) */\n"
"static void ps2_drain(void){\n"
"  for(int n = 0; n < 32; n++){ uint8_t st = inb(0x64); if(!(st & 1)) break; uint8_t b = inb(0x60); if(st & 0x20) mouse_byte(b); else kbd_byte(b); }\n"
"}\n"
"static void kbd_irq(void){ ps2_drain(); }\n"
"static void mouse_irq(void){ ps2_drain(); }\n"
"static void kbc_wait_w(void){ for(int i = 0; i < 100000 && (inb(0x64) & 2); i++) ; }\n"
"static void kbc_wait_r(void){ for(int i = 0; i < 100000 && !(inb(0x64) & 1); i++) ; }\n"
"static void mouse_cmd(uint8_t c){ kbc_wait_w(); outb(0x64, 0xD4); kbc_wait_w(); outb(0x60, c); kbc_wait_r(); (void)inb(0x60); }\n"
"static void ps2_init(void){\n"
"  kbc_wait_w(); outb(0x64, 0xA8); kbc_wait_w(); outb(0x64, 0x20); kbc_wait_r(); uint8_t cfg = inb(0x60); cfg |= 3; cfg &= (uint8_t)~0x10; cfg &= (uint8_t)~0x20;\n"
"  kbc_wait_w(); outb(0x64, 0x60); kbc_wait_w(); outb(0x60, cfg);\n"
"  mouse_cmd(0xF6); mouse_cmd(0xF3); mouse_cmd(100); mouse_cmd(0xE8); mouse_cmd(2); mouse_cmd(0xE6); mouse_cmd(0xF4);\n"
"  while(inb(0x64) & 1) (void)inb(0x60);\n"
"}\n"
"static char kdn[16][16]; static int kdc;\n"
"double rt_keydown(const char *n){ for(int i = 0; i < kdc; i++) if(rt_streq(kdn[i], n)) return 1; return 0; }\n"
"static void kd_set(const char *n, int down){\n"
"  for(int i = 0; i < kdc; i++) if(rt_streq(kdn[i], n)){ if(!down){ kdn[i][0] = kdn[kdc - 1][0]; rt_scpy(kdn[i], 16, kdn[kdc - 1]); kdc--; } return; }\n"
"  if(down && kdc < 16) rt_scpy(kdn[kdc++], 16, n);\n"
"}\n"
"\n"
"/* ---------------------------------------------------------------- event handlers */\n"
"typedef struct { int mode; void (*fn)(void); } EH;\n"
"static EH keh[16], meh[16]; static int nk, nm_;\n"
"typedef struct { uint32_t every; uint64_t next; void (*fn)(void); } TH; static TH th[16]; static int nt;\n"
"static int mode_of(const char *s, int mouse){ if(!s[0]) return 0; char c = (char)(s[0] | 32); if(mouse) return c == 'm' \? 1 : c == 'd' \? 2 : 3; return c == 'd' \? 2 : 3; }\n"
"void rt_on_key(const char *sub, void (*fn)(void)){ if(nk < 16){ keh[nk].mode = mode_of(sub, 0); keh[nk++].fn = fn; } }\n"
"void rt_on_mouse(const char *sub, void (*fn)(void)){ if(nm_ < 16){ meh[nm_].mode = mode_of(sub, 1); meh[nm_++].fn = fn; } }\n"
"void rt_on_timer(long long ms, void (*fn)(void)){ if(nt < 16){ th[nt].every = (uint32_t)(ms < 10 \? 10 : ms); th[nt].next = ticks_ms + th[nt].every; th[nt++].fn = fn; } }\n"
"static void canvas_flush(void);\n"
"static int poll_busy;\n"
"static void rt_poll(void){\n"
"  if(poll_busy) return; poll_busy = 1;\n"
"  if(upending && uon) rt_irq_enable(1);\n"
"  while(kqh != kqt){\n"
"    KEv e = kq[kqh]; kqh = (kqh + 1) & 63; kd_set(e.key, e.down);\n"
"    rt_scpy(rt_key, 16, e.key);\n"
"    for(int i = 0; i < nk; i++) if(keh[i].mode == 0 || keh[i].mode == (e.down \? 2 : 3)) keh[i].fn();\n"
"  }\n"
"  while(mqh != mqt){\n"
"    MEv e = mq[mqh]; mqh = (mqh + 1) & 63; rt_mx = e.x; rt_my = e.y; if(e.kind == 1) rt_mb = e.b; else if(e.kind == 2) rt_mb = 0;\n"
"    for(int i = 0; i < nm_; i++) if(meh[i].mode == 0 || meh[i].mode == e.kind + 1) meh[i].fn();\n"
"  }\n"
"  for(int i = 0; i < nt; i++) if(ticks_ms >= th[i].next){ th[i].next = ticks_ms + th[i].every; th[i].fn(); }\n"
"  canvas_flush(); poll_busy = 0;\n"
"}\n"
"void rt_idle(void){ rt_poll(); __asm__ volatile(\"hlt\"); }\n"
"void rt_wait_ms(double ms){ uint64_t end = ticks_ms + (ms > 0 \? (uint64_t)ms : 0); do { rt_poll(); __asm__ volatile(\"hlt\"); } while(ticks_ms < end); }\n"
"void rt_wait_key(void){ int h = kqh; (void)h; for(;;){ while(kqh != kqt){ KEv e = kq[kqh]; kqh = (kqh + 1) & 63; kd_set(e.key, e.down); if(e.down && e.key[0] != 'S' && e.key[0] != 'C' && e.key[0] != 'A') return; } rt_poll(); __asm__ volatile(\"hlt\"); } }\n"
"void rt_sound(double f, double ms){\n"
"  if(f >= 20){ uint32_t d = (uint32_t)(1193180.0 / f); outb(0x43, 0xB6); outb(0x42, (uint8_t)d); outb(0x42, (uint8_t)(d >> 8)); outb(0x61, inb(0x61) | 3); }\n"
"  rt_wait_ms(ms); outb(0x61, inb(0x61) & 0xFC);\n"
"}\n"
"\n"
"/* ---------------------------------------------------------------- canvas (Screen:*) */\n"
"static uint32_t *bb; static int bw, bh, bdirty;\n"
"void rt_res(long long w, long long h){\n"
"  if(w < 8) w = 8; if(h < 8) h = 8; if(w > 4096 || h > 2400) rt_panic(\"Screen:Resolution is too large\");\n"
"  if(!fb_ok || !bga_base || fb_w != (uint32_t)w || fb_h != (uint32_t)h){ if(bga_base && (fb_w != (uint32_t)w || fb_h != (uint32_t)h)) bga_mode((int)w, (int)h); }\n"
"  if(!fb_ok) return;\n"
"  if(bb) kfree(bb);\n"
"  bb = kalloc((size_t)w * (size_t)h * 4); if(!bb) rt_panic(\"Screen:Resolution: out of memory\");\n"
"  memset(bb, 0, (size_t)w * (size_t)h * 4); bw = (int)w; bh = (int)h; cvw = bw; cvh = bh; con_fb = 0; bdirty = 1; rt_mx = bw / 2; rt_my = bh / 2;\n"
"  if(fb_w != (uint32_t)w || fb_h != (uint32_t)h) fb_fill(0);\n"
"}\n"
"static void canvas_flush(void){\n"
"  if(!bdirty || !bb || !fb_ok) return; bdirty = 0;\n"
"  uint32_t k = fb_w / (uint32_t)bw; uint32_t k2 = fb_h / (uint32_t)bh; if(k2 < k) k = k2; if(k < 1) k = 1;\n"
"  uint32_t ox = (fb_w > (uint32_t)bw * k) \? (fb_w - (uint32_t)bw * k) / 2 : 0, oy = (fb_h > (uint32_t)bh * k) \? (fb_h - (uint32_t)bh * k) / 2 : 0;\n"
"  for(int y = 0; y < bh; y++){\n"
"    uint32_t py = oy + (uint32_t)y * k; if(py >= fb_h) break;\n"
"    uint32_t *row = (uint32_t *)(fb + (size_t)py * fb_pitch) + ox;\n"
"    if(k == 1){ memcpy(row, bb + (size_t)y * (size_t)bw, (size_t)bw * 4); continue; }\n"
"    for(int x = 0; x < bw; x++){ uint32_t c = bb[(size_t)y * (size_t)bw + (size_t)x]; for(uint32_t i = 0; i < k && ox + (uint32_t)x * k + i < fb_w; i++) row[(uint32_t)x * k + i] = c; }\n"
"    for(uint32_t j = 1; j < k && py + j < fb_h; j++) memcpy((uint8_t *)row + (size_t)j * fb_pitch, row, (size_t)bw * k * 4 > (size_t)(fb_w - ox) * 4 \? (size_t)(fb_w - ox) * 4 : (size_t)bw * k * 4);\n"
"  }\n"
"}\n"
"void rt_present(void){ bdirty = 1; canvas_flush(); }\n"
"void rt_clear(uint32_t c){ if(!bb) return; for(long long i = 0; i < (long long)bw * bh; i++) bb[i] = c; bdirty = 1; }\n"
"void rt_pixel(long long x, long long y, uint32_t c){ if(bb && x >= 0 && y >= 0 && x < bw && y < bh){ bb[(size_t)y * (size_t)bw + (size_t)x] = c; bdirty = 1; } }\n"
"void rt_rect(long long x, long long y, long long w, long long h, uint32_t c, int line){\n"
"  if(line){ rt_line(x, y, x + w - 1, y, c); rt_line(x, y + h - 1, x + w - 1, y + h - 1, c); rt_line(x, y, x, y + h - 1, c); rt_line(x + w - 1, y, x + w - 1, y + h - 1, c); return; }\n"
"  if(!bb) return; long long x0 = x < 0 \? 0 : x, y0 = y < 0 \? 0 : y, x1 = x + w > bw \? bw : x + w, y1 = y + h > bh \? bh : y + h;\n"
"  for(long long j = y0; j < y1; j++) for(long long i = x0; i < x1; i++) bb[(size_t)j * (size_t)bw + (size_t)i] = c;\n"
"  bdirty = 1;\n"
"}\n"
"void rt_line(long long x0, long long y0, long long x1, long long y1, uint32_t c){\n"
"  long long dx = x1 > x0 \? x1 - x0 : x0 - x1, dy = y1 > y0 \? y0 - y1 : y1 - y0, sx = x0 < x1 \? 1 : -1, sy = y0 < y1 \? 1 : -1, e = dx + dy;\n"
"  for(;;){ rt_pixel(x0, y0, c); if(x0 == x1 && y0 == y1) break; long long e2 = 2 * e; if(e2 >= dy){ e += dy; x0 += sx; } if(e2 <= dx){ e += dx; y0 += sy; } }\n"
"}\n"
"void rt_circle(long long x, long long y, long long r, uint32_t c, int fill){\n"
"  if(r < 0) return; for(long long j = -r; j <= r; j++) for(long long i = -r; i <= r; i++){ long long d = i * i + j * j; if(fill \? d <= r * r : (d <= r * r && d > (r - 1) * (r - 1))) rt_pixel(x + i, y + j, c); }\n"
"}\n"
"void rt_text(long long x, long long y, const char *s, uint32_t c, long long size){\n"
"  if(!bb) return; int sc = (int)((size + 4) / 8); if(sc < 1) sc = 1;\n"
"  for(; *s; s++, x += 8 * sc){\n"
"    unsigned ch = (unsigned char)*s; if(ch == ' ') continue; if(ch < 0x20 || (ch >= 0x7F && ch < 0xA0)) ch = '\?'; const unsigned char *g = NW_FONT[ch - 0x20];\n"
"    for(int j = 0; j < 16; j++) for(int i = 0; i < 8; i++) if(g[j] & (0x80 >> i)) for(int a = 0; a < sc; a++) for(int b = 0; b < sc; b++) rt_pixel(x + i * sc + b, y + j * sc + a, c);\n"
"  }\n"
"}\n"
"\n"
"/* ---------------------------------------------------------------- start */\n"
"void kmain(uint32_t mbi, uint32_t magic){\n"
"  ser_init(); ser_put('A');\n"
"  {   /* make sure SSE/x87 are usable (EM=0, TS=0, MP=1, NE=1, OSFXSR, OSXMMEXCPT) - writing the registers again here also refreshes the CPU's cached mode flags */\n"
"    uint64_t cr0, cr4;\n"
"    __asm__ volatile(\"mov %%cr0,%0\" : \"=r\"(cr0)); cr0 = (cr0 & ~(uint64_t)0xC) | 0x22; __asm__ volatile(\"mov %0,%%cr0\" : : \"r\"(cr0));\n"
"    __asm__ volatile(\"mov %%cr4,%0\" : \"=r\"(cr4)); cr4 |= 0x600; __asm__ volatile(\"mov %0,%%cr4\" : : \"r\"(cr4));\n"
"    __asm__ volatile(\"fninit\");\n"
"  }\n"
"  ser_put('G');\n"
"  __asm__ volatile(\"pxor %%xmm0,%%xmm0\" : : : \"xmm0\"); ser_put('S');\n"
"  { volatile double dd = 1.5; dd = dd * 2.0; if(dd == 3.0) ser_put('T'); }\n"
"  uintptr_t hi = 64u << 20;\n"
"  const uint32_t *mb = (const uint32_t *)(uintptr_t)mbi;\n"
"  if(magic == 0x2BADB002u && mb){\n"
"    if(mb[0] & 1) hi = ((uintptr_t)1 << 20) + (uintptr_t)mb[2] * 1024;\n"
"    if(hi > ((uintptr_t)3 << 30)) hi = (uintptr_t)3 << 30;\n"
"    if(mb[0] & (1u << 12)){   /* framebuffer info */\n"
"      uint64_t addr = *(const uint64_t *)(uintptr_t)(mbi + 88); uint32_t pitch = mb[24], w = mb[25], h = mb[26]; uint8_t bpp = *(const uint8_t *)(uintptr_t)(mbi + 108), type = *(const uint8_t *)(uintptr_t)(mbi + 109);\n"
"      if(type == 1 && bpp == 32 && addr){ fb = (uint8_t *)(uintptr_t)addr; fb_w = w; fb_h = h; fb_pitch = pitch; fb_ok = 1; }\n"
"    }\n"
"  }\n"
"  if(hi > ((uintptr_t)8 << 20)) hi -= (uintptr_t)2 << 20;     /* QEMU/firmware keep tables at the very top of RAM */\n"
"  heap_init((uintptr_t)_end, hi); ser_put('B');\n"
"  if(bga_find()){ if(!fb_ok) bga_mode(1024, 768); }\n"
"  ser_put('C'); if(fb_ok) fb_fill(0); ser_put('D');\n"
"  pic_init(); pit_init(); ps2_init(); ser_put('E');\n"
"  __asm__ volatile(\"sti\"); ser_put('F'); puts_(\"\\n\");\n"
"  log_main();\n"
"  for(;;){ rt_idle(); if(!nk && !nm_ && !nt && !ntm && !bb){ puts_(\"[end]\\n\"); rt_poweroff(); } }\n"
"}\n"
"\n"
"#ifdef OS_MODE\n"
"#include \"os_kernel.c\"\n"
"#endif\n"},
{"rt_host.c",
"/* rt_host.c - runs a --bare program as an ordinary Linux process (for differential tests against the interpreter).\n"
"   Ports and interrupts are simulated (no hardware), the screen is an in-memory buffer. */\n"
"#include \"rt.h\"\n"
"#include <stdio.h>\n"
"#include <stdlib.h>\n"
"#include <string.h>\n"
"double rt_mx, rt_my, rt_mb; char rt_key[16];\n"
"double rt_keydown(const char *n){ (void)n; return 0; }\n"
"void rt_putc(char c){ putchar(c); }\n"
"void rt_panic(const char *m){ fflush(stdout); fprintf(stderr, \"PANIC: %s\\n\", m); exit(3); }\n"
"void rt_stop(void){ fflush(stdout); exit(0); }\n"
"static uint32_t portmem[65536];\n"
"uint32_t rt_in8(long long p){ return portmem[p & 0xFFFF] & 255; } uint32_t rt_in16(long long p){ return portmem[p & 0xFFFF] & 65535; } uint32_t rt_in32(long long p){ return portmem[p & 0xFFFF]; }\n"
"void rt_out8(long long p, long long v){ portmem[p & 0xFFFF] = (uint32_t)v & 255; } void rt_out16(long long p, long long v){ portmem[p & 0xFFFF] = (uint32_t)v & 65535; } void rt_out32(long long p, long long v){ portmem[p & 0xFFFF] = (uint32_t)v; }\n"
"double rt_ram_r(long long a, int n){ uint64_t v = 0; memcpy(&v, (void *)(uintptr_t)a, (size_t)n); return (double)v; }\n"
"void rt_ram_w(long long a, int n, uint64_t v){ memcpy((void *)(uintptr_t)a, &v, (size_t)n); }\n"
"long long rt_alloc(long long n){ return (long long)(uintptr_t)calloc(1, (size_t)n); }\n"
"void rt_free(long long a){ free((void *)(uintptr_t)a); }\n"
"void rt_copy(long long d, long long s, long long n){ memmove((void *)(uintptr_t)d, (void *)(uintptr_t)s, (size_t)n); }\n"
"void rt_cpu_halt(void){ rt_stop(); }\n"
"void rt_poweroff(void){ rt_stop(); } void rt_reset(void){ rt_stop(); }\n"
"uint64_t rt_tick(void){ static uint64_t t; return t += 1000; }\n"
"void rt_cpuid(long long l, long long s, uint32_t r[4]){ (void)l; (void)s; r[0] = r[1] = r[2] = r[3] = 0; }\n"
"const char *rt_vendor(uint32_t r[4]){ (void)r; return \"Host\"; }\n"
"void rt_irq_enable(int on){ (void)on; } void rt_irq_set(long long n, void (*fn)(void)){ (void)n; (void)fn; }\n"
"void rt_irq_raise(long long n){ (void)n; } void rt_irq_timer(long long n, long long ms){ (void)n; (void)ms; }\n"
"static uint32_t *fb; static long long fw, fh;\n"
"void rt_res(long long w, long long h){ free(fb); fw = w; fh = h; fb = calloc((size_t)(w * h), 4); }\n"
"void rt_clear(uint32_t c){ for(long long i = 0; i < fw * fh; i++) fb[i] = c; }\n"
"void rt_pixel(long long x, long long y, uint32_t c){ if(fb && x >= 0 && y >= 0 && x < fw && y < fh) fb[y * fw + x] = c; }\n"
"void rt_rect(long long x, long long y, long long w, long long h, uint32_t c, int line){\n"
"  if(line){ rt_line(x, y, x + w - 1, y, c); rt_line(x, y + h - 1, x + w - 1, y + h - 1, c); rt_line(x, y, x, y + h - 1, c); rt_line(x + w - 1, y, x + w - 1, y + h - 1, c); return; }\n"
"  for(long long j = 0; j < h; j++) for(long long i = 0; i < w; i++) rt_pixel(x + i, y + j, c);\n"
"}\n"
"void rt_line(long long x0, long long y0, long long x1, long long y1, uint32_t c){\n"
"  long long dx = x1 > x0 \? x1 - x0 : x0 - x1, dy = y1 > y0 \? y0 - y1 : y1 - y0, sx = x0 < x1 \? 1 : -1, sy = y0 < y1 \? 1 : -1, e = dx + dy;\n"
"  for(;;){ rt_pixel(x0, y0, c); if(x0 == x1 && y0 == y1) break; long long e2 = 2 * e; if(e2 >= dy){ e += dy; x0 += sx; } if(e2 <= dx){ e += dx; y0 += sy; } }\n"
"}\n"
"void rt_circle(long long x, long long y, long long r, uint32_t c, int fill){ for(long long j = -r; j <= r; j++) for(long long i = -r; i <= r; i++){ long long d = i * i + j * j; if(fill \? d <= r * r : (d <= r * r && d > (r - 1) * (r - 1))) rt_pixel(x + i, y + j, c); } }\n"
"void rt_text(long long x, long long y, const char *s, uint32_t c, long long size){ (void)x; (void)y; (void)s; (void)c; (void)size; }\n"
"void rt_present(void){}\n"
"void rt_on_key(const char *s, void (*f)(void)){ (void)s; (void)f; } void rt_on_mouse(const char *s, void (*f)(void)){ (void)s; (void)f; } void rt_on_timer(long long m, void (*f)(void)){ (void)m; (void)f; }\n"
"void rt_idle(void){} void rt_wait_ms(double ms){ (void)ms; } void rt_wait_key(void){} void rt_sound(double f, double m){ (void)f; (void)m; }\n"
"int main(void){ log_main(); fflush(stdout); return 0; }\n"},
{"boot.S",
"/* boot.S - multiboot1 entry (32-bit) -> long mode -> kmain().  Also the 256 interrupt stubs.\n"
"   Works with GRUB (\"multiboot /boot/kernel.elf\") and with QEMU \"-kernel\" (after objcopy to elf32-i386, see build.sh). */\n"
".set MB_MAGIC,    0x1BADB002\n"
".ifdef MB_VIDEO\n"
".set MB_FLAGS,    0x00000007            /* page-align modules, memory info, video mode (GRUB sets a 1024x768x32 framebuffer) */\n"
".else\n"
".set MB_FLAGS,    0x00000003            /* page-align modules, memory info (QEMU -kernel rejects the video-mode bit) */\n"
".endif\n"
".set MB_CHECKSUM, -(MB_MAGIC + MB_FLAGS)\n"
"\n"
".section .multiboot, \"a\"\n"
".align 4\n"
".long MB_MAGIC\n"
".long MB_FLAGS\n"
".long MB_CHECKSUM\n"
".long 0, 0, 0, 0, 0                     /* address fields (unused: ELF) */\n"
".long 0                                 /* linear graphics mode */\n"
".ifndef MB_W\n"
".set MB_W, 1024\n"
".set MB_H, 768\n"
".endif\n"
".long MB_W, MB_H, 32\n"
"\n"
".section .bootdata, \"aw\", @nobits\n"
".align 4096\n"
"pml4:  .skip 4096\n"
"pdpt:  .skip 4096\n"
"pd:    .skip 4096 * 4\n"
".align 16\n"
"idt64: .skip 4096\n"
".align 16\n"
".skip 65536\n"
"stack_top:\n"
"mb_magic: .skip 4\n"
"mb_info:  .skip 4\n"
"\n"
".macro DBG c                            /* boot progress marker on COM1 (clobbers dx, al) */\n"
"    mov $0x3F8, %dx\n"
"    mov $\\c, %al\n"
"    out %al, %dx\n"
".endm\n"
".section .text\n"
".code32\n"
".global _start\n"
"_start:\n"
"    cli\n"
"    cld\n"
"    mov $stack_top, %esp\n"
"    mov %eax, mb_magic\n"
"    mov %ebx, mb_info\n"
"    DBG '1'\n"
"    /* PML4[0] -> PDPT; PDPT[0..3] -> four page directories of 2 MB pages (identity map of the first 4 GB) */\n"
"    mov $pdpt, %eax\n"
"    or $3, %eax\n"
"    mov %eax, pml4\n"
"    xor %ecx, %ecx\n"
"1:  mov %ecx, %eax\n"
"    shl $12, %eax\n"
"    add $pd, %eax\n"
"    or $3, %eax\n"
"    mov %eax, pdpt(,%ecx,8)\n"
"    inc %ecx\n"
"    cmp $4, %ecx\n"
"    jne 1b\n"
"    xor %ecx, %ecx\n"
"2:  mov %ecx, %eax\n"
"    shl $21, %eax\n"
"    or $0x83, %eax                      /* present, writable, 2 MB */\n"
"    cmp $1536, %ecx                     /* >= 3 GB: device memory, uncached */\n"
"    jb 3f\n"
"    or $0x18, %eax\n"
"3:  mov %eax, pd(,%ecx,8)\n"
"    inc %ecx\n"
"    cmp $2048, %ecx\n"
"    jne 2b\n"
"    DBG '2'\n"
"    mov %cr4, %eax\n"
"    or $0x620, %eax                     /* PAE, OSFXSR, OSXMMEXCPT */\n"
"    mov %eax, %cr4\n"
"    mov $pml4, %eax\n"
"    mov %eax, %cr3\n"
"    mov $0xC0000080, %ecx\n"
"    rdmsr\n"
"    or $0x100, %eax                     /* LME */\n"
"    wrmsr\n"
"    mov %cr0, %eax\n"
"    and $0xFFFFFFFB, %eax               /* clear EM */\n"
"    or $0x80000003, %eax                /* PG, MP, PE */\n"
"    mov %eax, %cr0\n"
"    DBG '3'\n"
"    lgdt gdt_ptr\n"
"    ljmp $0x08, $long_entry\n"
"\n"
".code64\n"
"long_entry:\n"
"    mov $0x3F8, %dx\n"
"    mov $'4', %al\n"
"    out %al, %dx\n"
"    mov $0x10, %ax\n"
"    mov %ax, %ds\n"
"    mov %ax, %es\n"
"    mov %ax, %ss\n"
"    xor %ax, %ax\n"
"    mov %ax, %fs\n"
"    mov %ax, %gs\n"
"    mov $stack_top, %rsp\n"
"    cld\n"
"    xor %ebp, %ebp\n"
"    /* IDT first, so that any CPU exception from here on is reported on COM1 instead of causing a silent triple fault */\n"
"    lea isr_table(%rip), %rsi\n"
"    lea idt64(%rip), %rdi\n"
"    mov $256, %ecx\n"
"6:  mov (%rsi), %rax\n"
"    mov %ax, (%rdi)\n"
"    movw $0x08, 2(%rdi)\n"
"    movb $0, 4(%rdi)\n"
"    movb $0x8E, 5(%rdi)\n"
"    shr $16, %rax\n"
"    mov %ax, 6(%rdi)\n"
"    shr $16, %rax\n"
"    mov %eax, 8(%rdi)\n"
"    movl $0, 12(%rdi)\n"
"    add $8, %rsi\n"
"    add $16, %rdi\n"
"    dec %ecx\n"
"    jnz 6b\n"
"    lea idt_ptr(%rip), %rax\n"
"    lidt (%rax)\n"
"    mov $0x3F8, %dx\n"
"    mov $'5', %al\n"
"    out %al, %dx\n"
"    mov mb_info(%rip), %edi             /* kmain(mbi, magic): loaded AFTER the IDT loop, which uses rsi/rdi */\n"
"    mov mb_magic(%rip), %esi\n"
"    call kmain\n"
"4:  cli\n"
"    hlt\n"
"    jmp 4b\n"
"\n"
".section .data\n"
".align 8\n"
"idt_ptr:\n"
"    .word 4095\n"
"    .quad idt64\n"
".section .rodata\n"
".align 16\n"
"gdt:\n"
"    .quad 0\n"
"    .quad 0x00AF9A000000FFFF            /* 0x08: 64-bit code */\n"
"    .quad 0x00CF92000000FFFF            /* 0x10: data */\n"
"gdt_ptr:\n"
"    .word 23\n"
"    .long gdt\n"
"\n"
"/* ---- interrupt stubs ---- */\n"
".section .text\n"
".code64\n"
".macro ISR_NOERR n\n"
"isr_\\n:\n"
"    pushq $0\n"
"    pushq $\\n\n"
"    jmp isr_common\n"
".endm\n"
".macro ISR_ERR n\n"
"isr_\\n:\n"
"    pushq $\\n\n"
"    jmp isr_common\n"
".endm\n"
".altmacro\n"
".macro ISR_AUTO n\n"
"  .if (\\n == 8) || (\\n >= 10 && \\n <= 14) || (\\n == 17) || (\\n == 21) || (\\n == 29) || (\\n == 30)\n"
"    ISR_ERR \\n\n"
"  .else\n"
"    ISR_NOERR \\n\n"
"  .endif\n"
".endm\n"
".set i, 0\n"
".rept 256\n"
"    ISR_AUTO %i\n"
"    .set i, i + 1\n"
".endr\n"
"\n"
"isr_common:\n"
"    push %rax\n"
"    push %rcx\n"
"    push %rdx\n"
"    push %rbx\n"
"    push %rbp\n"
"    push %rsi\n"
"    push %rdi\n"
"    push %r8\n"
"    push %r9\n"
"    push %r10\n"
"    push %r11\n"
"    push %r12\n"
"    push %r13\n"
"    push %r14\n"
"    push %r15\n"
"    mov %rsp, %rbx\n"
"    sub $512, %rsp\n"
"    and $-16, %rsp\n"
"    fxsave (%rsp)\n"
"    mov %rbx, %rdi                      /* frame pointer */\n"
"    cld\n"
"    call isr_dispatch\n"
"    fxrstor (%rsp)\n"
"    mov %rbx, %rsp\n"
"    pop %r15\n"
"    pop %r14\n"
"    pop %r13\n"
"    pop %r12\n"
"    pop %r11\n"
"    pop %r10\n"
"    pop %r9\n"
"    pop %r8\n"
"    pop %rdi\n"
"    pop %rsi\n"
"    pop %rbp\n"
"    pop %rbx\n"
"    pop %rdx\n"
"    pop %rcx\n"
"    pop %rax\n"
"    add $16, %rsp\n"
"    iretq\n"
"\n"
".section .rodata\n"
".align 8\n"
".global isr_table\n"
"isr_table:\n"
".macro ISR_ENTRY n\n"
"    .quad isr_\\n\n"
".endm\n"
".set i, 0\n"
".rept 256\n"
"    ISR_ENTRY %i\n"
"    .set i, i + 1\n"
".endr\n"},
{"linker.ld",
"ENTRY(_start)\n"
"SECTIONS\n"
"{\n"
"  . = 1M;\n"
"  .multiboot : { KEEP(*(.multiboot)) }\n"
"  .text : ALIGN(4096) { *(.text .text.*) }\n"
"  .rodata : ALIGN(4096) { *(.rodata .rodata.*) }\n"
"  .data : ALIGN(4096) { *(.data .data.*) }\n"
"  .bss : ALIGN(4096) { *(.bootdata) *(COMMON) *(.bss .bss.*) }\n"
"  . = ALIGN(4096);\n"
"  _end = .;\n"
"  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }\n"
"}\n"},
{"font.h",
"/* 8x16 glyphs U+0020..U+00FF (GNU Unifont subset, GPL-2.0+ with font exception), one byte per row, MSB = left pixel */\n"
"static const unsigned char NW_FONT[224][16] = {\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x22,0x22,0x22,0x22,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x12,0x12,0x12,0x7e,0x24,0x24,0x7e,0x48,0x48,0x48,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x08,0x3e,0x49,0x48,0x38,0x0e,0x09,0x49,0x3e,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x31,0x4a,0x4a,0x34,0x08,0x08,0x16,0x29,0x29,0x46,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x1c,0x22,0x22,0x14,0x18,0x29,0x45,0x42,0x46,0x39,0x00,0x00},{0x00,0x00,0x08,0x08,0x08,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x04,0x08,0x08,0x10,0x10,0x10,0x10,0x10,0x10,0x08,0x08,0x04,0x00},{0x00,0x00,0x00,0x20,0x10,0x10,0x08,0x08,0x08,0x08,0x08,0x08,0x10,0x10,0x20,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x49,0x2a,0x1c,0x2a,0x49,0x08,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x7f,0x08,0x08,0x08,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x08,0x08,0x10},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00},{0x00,0x00,0x00,0x00,0x02,0x02,0x04,0x08,0x08,0x10,0x10,0x20,0x40,0x40,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x18,0x24,0x42,0x46,0x4a,0x52,0x62,0x42,0x24,0x18,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x18,0x28,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x02,0x0c,0x10,0x20,0x40,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x02,0x1c,0x02,0x02,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x04,0x0c,0x14,0x24,0x44,0x44,0x7e,0x04,0x04,0x04,0x00,0x00},{0x00,0x00,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x02,0x02,0x02,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x1c,0x20,0x40,0x40,0x7c,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x7e,0x02,0x02,0x04,0x04,0x04,0x08,0x08,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x3c,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x3e,0x02,0x02,0x02,0x04,0x38,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x18,0x08,0x08,0x10,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x02,0x04,0x08,0x10,0x20,0x10,0x08,0x04,0x02,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7e,0x00,0x00,0x00,0x7e,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x40,0x20,0x10,0x08,0x04,0x08,0x10,0x20,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x02,0x04,0x08,0x08,0x00,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x1c,0x22,0x4a,0x56,0x52,0x52,0x52,0x4e,0x20,0x1e,0x00,0x00},{0x00,0x00,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x7c,0x42,0x42,0x42,0x7c,0x42,0x42,0x42,0x42,0x7c,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x40,0x40,0x40,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x78,0x44,0x42,0x42,0x42,0x42,0x42,0x42,0x44,0x78,0x00,0x00},{0x00,0x00,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x40,0x4e,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x1f,0x04,0x04,0x04,0x04,0x04,0x04,0x44,0x44,0x38,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x44,0x48,0x50,0x60,0x60,0x50,0x48,0x44,0x42,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x42,0x66,0x66,0x5a,0x5a,0x42,0x42,0x42,0x42,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x42,0x62,0x62,0x52,0x52,0x4a,0x4a,0x46,0x46,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x7c,0x42,0x42,0x42,0x7c,0x40,0x40,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x5a,0x66,0x3c,0x03,0x00},\n"
"{0x00,0x00,0x00,0x00,0x7c,0x42,0x42,0x42,0x7c,0x48,0x44,0x44,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x30,0x0c,0x02,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x7f,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x41,0x41,0x41,0x22,0x22,0x22,0x14,0x14,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x5a,0x5a,0x66,0x66,0x42,0x42,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x42,0x42,0x24,0x24,0x18,0x18,0x24,0x24,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x41,0x41,0x22,0x22,0x14,0x08,0x08,0x08,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x7e,0x02,0x02,0x04,0x08,0x10,0x20,0x40,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x0e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x0e,0x00},\n"
"{0x00,0x00,0x00,0x00,0x40,0x40,0x20,0x10,0x10,0x08,0x08,0x04,0x02,0x02,0x00,0x00},{0x00,0x00,0x00,0x70,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x70,0x00},\n"
"{0x00,0x00,0x18,0x24,0x42,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7f,0x00},\n"
"{0x00,0x20,0x10,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x00,0x40,0x40,0x40,0x5c,0x62,0x42,0x42,0x42,0x42,0x62,0x5c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x40,0x40,0x40,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x02,0x02,0x02,0x3a,0x46,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x0c,0x10,0x10,0x10,0x7c,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x02,0x3a,0x44,0x44,0x44,0x38,0x20,0x3c,0x42,0x42,0x3c},\n"
"{0x00,0x00,0x00,0x40,0x40,0x40,0x5c,0x62,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x08,0x08,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x00,0x00,0x00,0x04,0x04,0x00,0x0c,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x48,0x30},{0x00,0x00,0x00,0x40,0x40,0x40,0x44,0x48,0x50,0x60,0x50,0x48,0x44,0x42,0x00,0x00},\n"
"{0x00,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x76,0x49,0x49,0x49,0x49,0x49,0x49,0x49,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x5c,0x62,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x5c,0x62,0x42,0x42,0x42,0x42,0x62,0x5c,0x40,0x40},{0x00,0x00,0x00,0x00,0x00,0x00,0x3a,0x46,0x42,0x42,0x42,0x42,0x46,0x3a,0x02,0x02},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x5c,0x62,0x42,0x40,0x40,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x30,0x0c,0x02,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x10,0x10,0x10,0x7c,0x10,0x10,0x10,0x10,0x10,0x0c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x24,0x24,0x24,0x18,0x18,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x41,0x49,0x49,0x49,0x49,0x49,0x49,0x36,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x24,0x18,0x18,0x24,0x42,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x26,0x1a,0x02,0x02,0x3c},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x7e,0x02,0x04,0x08,0x10,0x20,0x40,0x7e,0x00,0x00},{0x00,0x00,0x00,0x0c,0x10,0x10,0x08,0x08,0x10,0x20,0x10,0x08,0x08,0x10,0x10,0x0c},\n"
"{0x00,0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08},{0x00,0x00,0x00,0x30,0x08,0x08,0x10,0x10,0x08,0x04,0x08,0x10,0x10,0x08,0x08,0x30},\n"
"{0x00,0x00,0x00,0x31,0x49,0x46,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x08,0x00,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x08,0x08,0x3e,0x49,0x48,0x48,0x49,0x3e,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x0e,0x10,0x10,0x10,0x7c,0x10,0x10,0x10,0x3e,0x61,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x42,0x3c,0x24,0x42,0x42,0x24,0x3c,0x42,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x41,0x22,0x14,0x08,0x7f,0x08,0x7f,0x08,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x08,0x00,0x00,0x08,0x08,0x08,0x08,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x3c,0x42,0x42,0x3c,0x02,0x42,0x3c,0x00,0x00},\n"
"{0x24,0x24,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x99,0xa5,0xa1,0xa1,0xa5,0x99,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x1c,0x02,0x1e,0x22,0x1e,0x00,0x3e,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x12,0x12,0x24,0x24,0x48,0x24,0x24,0x12,0x12,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7e,0x02,0x02,0x02,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x3c,0x42,0xb9,0xa5,0xa5,0xb9,0xa9,0xa5,0x42,0x3c,0x00,0x00},{0x00,0x00,0x7e,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x18,0x24,0x24,0x18,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x08,0x08,0x08,0x7f,0x08,0x08,0x08,0x00,0x7f,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x38,0x44,0x04,0x18,0x20,0x40,0x7c,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x38,0x44,0x04,0x38,0x04,0x44,0x38,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x04,0x08,0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x66,0x59,0x40,0x80},\n"
"{0x00,0x00,0x00,0x00,0x3f,0x7a,0x7a,0x7a,0x3a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x30},{0x00,0x00,0x00,0x10,0x30,0x50,0x10,0x10,0x10,0x7c,0x00,0x00,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x1c,0x22,0x22,0x22,0x1c,0x00,0x3e,0x00,0x00,0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x48,0x48,0x24,0x24,0x12,0x24,0x24,0x48,0x48,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x22,0x62,0x24,0x28,0x28,0x12,0x16,0x2a,0x4e,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x22,0x62,0x24,0x28,0x28,0x14,0x1a,0x22,0x44,0x4e,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x62,0x12,0x24,0x18,0x68,0x12,0x16,0x2a,0x4e,0x42,0x00,0x00},{0x00,0x00,0x00,0x00,0x10,0x10,0x00,0x10,0x10,0x20,0x40,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x30,0x0c,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},{0x0c,0x30,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},\n"
"{0x18,0x24,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},{0x32,0x4c,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},\n"
"{0x24,0x24,0x00,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},{0x18,0x24,0x18,0x00,0x18,0x24,0x24,0x42,0x42,0x7e,0x42,0x42,0x42,0x42,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x1f,0x28,0x48,0x48,0x7f,0x48,0x48,0x48,0x48,0x4f,0x00,0x00},{0x00,0x00,0x00,0x00,0x3c,0x42,0x42,0x40,0x40,0x40,0x40,0x42,0x42,0x3c,0x08,0x30},\n"
"{0x30,0x0c,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},{0x0c,0x30,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},\n"
"{0x18,0x24,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},{0x24,0x24,0x00,0x00,0x7e,0x40,0x40,0x40,0x7c,0x40,0x40,0x40,0x40,0x7e,0x00,0x00},\n"
"{0x18,0x06,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x0c,0x30,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x18,0x24,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x24,0x24,0x00,0x00,0x3e,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x78,0x44,0x42,0x42,0xf2,0x42,0x42,0x42,0x44,0x78,0x00,0x00},{0x32,0x4c,0x00,0x00,0x42,0x62,0x62,0x52,0x52,0x4a,0x4a,0x46,0x46,0x42,0x00,0x00},\n"
"{0x30,0x0c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x0c,0x30,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x18,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x32,0x4c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x24,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x42,0x24,0x18,0x24,0x42,0x00,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x02,0x3a,0x44,0x46,0x4a,0x4a,0x52,0x52,0x62,0x22,0x5c,0x40,0x00},{0x30,0x0c,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x0c,0x30,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x18,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x24,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x0c,0x30,0x00,0x00,0x41,0x41,0x22,0x22,0x14,0x08,0x08,0x08,0x08,0x08,0x00,0x00},\n"
"{0x00,0x00,0x00,0x40,0x40,0x78,0x44,0x42,0x42,0x44,0x78,0x40,0x40,0x40,0x00,0x00},{0x00,0x00,0x00,0x00,0x38,0x44,0x44,0x48,0x58,0x44,0x42,0x42,0x52,0x4c,0x00,0x00},\n"
"{0x00,0x00,0x30,0x0c,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x18,0x24,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x32,0x4c,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x24,0x24,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x18,0x24,0x18,0x00,0x00,0x3c,0x42,0x02,0x3e,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x00,0x3e,0x49,0x09,0x3f,0x48,0x48,0x49,0x3e,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x3c,0x42,0x40,0x40,0x40,0x40,0x42,0x3c,0x08,0x30},\n"
"{0x00,0x00,0x30,0x0c,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x18,0x24,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},{0x00,0x00,0x24,0x24,0x00,0x00,0x3c,0x42,0x42,0x7e,0x40,0x40,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x30,0x0c,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x00,0x00,0x18,0x24,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},{0x00,0x00,0x24,0x24,0x00,0x00,0x18,0x08,0x08,0x08,0x08,0x08,0x08,0x3e,0x00,0x00},\n"
"{0x00,0x00,0x32,0x0c,0x14,0x22,0x02,0x3e,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x32,0x4c,0x00,0x00,0x5c,0x62,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00},\n"
"{0x00,0x00,0x30,0x0c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x18,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x32,0x4c,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},\n"
"{0x00,0x00,0x24,0x24,0x00,0x00,0x3c,0x42,0x42,0x42,0x42,0x42,0x42,0x3c,0x00,0x00},{0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x00,0x00,0x7e,0x00,0x00,0x18,0x00,0x00,0x00},\n"
"{0x00,0x00,0x00,0x00,0x00,0x02,0x3c,0x46,0x4a,0x4a,0x52,0x52,0x62,0x3c,0x40,0x00},{0x00,0x00,0x30,0x0c,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x0c,0x30,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x18,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},\n"
"{0x00,0x00,0x24,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x46,0x3a,0x00,0x00},{0x00,0x00,0x0c,0x30,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x26,0x1a,0x02,0x02,0x3c},\n"
"{0x00,0x00,0x00,0x40,0x40,0x40,0x5c,0x62,0x42,0x42,0x42,0x42,0x62,0x5c,0x40,0x40},{0x00,0x00,0x24,0x24,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x26,0x1a,0x02,0x02,0x3c},\n"
"};\n"},
{"build.sh",
"#!/bin/sh\n"
"# Builds the bare-metal kernel generated by `logl --bare`.   Needs gcc (x86-64), binutils; optional: grub-mkrescue + xorriso for an ISO.\n"
"#   ./build.sh            -> kernel.elf (64-bit ELF, for GRUB), kernel32.elf (for  qemu -kernel), and os.iso if grub-mkrescue exists\n"
"#   PROG=name ./build.sh  -> uses name.c (default: the only *_os .c file / prog.c)\n"
"set -e\n"
"cd \"$(dirname \"$0\")\"\n"
"CC=${CC:-gcc}\n"
"PROG=${PROG:-$(ls *.c | grep -v '^rt_\\|^ext_' | head -1 | sed 's/\\.c$//')}\n"
"CF=\"-std=gnu11 -O2 -Wall -Wno-misleading-indentation -Wno-unused-function -Wno-unused-variable -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -march=x86-64 -mtune=generic -mno-avx -mno-avx2 -mno-bmi -mno-bmi2 -mno-fma -mno-popcnt -mno-lzcnt -mno-movbe -fcf-protection=none -mno-red-zone -mcmodel=small -msse2 -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns -fno-tree-vectorize -fno-tree-slp-vectorize -mno-mmx -nostdlib\"\n"
"$CC $CF -c boot.S -o boot.o                           # no video request: what QEMU -kernel accepts\n"
"$CC $CF -Wa,--defsym,MB_VIDEO=1 -c boot.S -o boot_video.o   # asks GRUB for a 1024x768x32 framebuffer\n"
"$CC $CF -c rt_kernel.c -o rt_kernel.o\n"
"$CC $CF -c \"$PROG.c\" -o prog.o\n"
"EXT=\"\"\n"
"for f in ext_*.c ext_*.S ext_*.s; do                  # C / assembly files added with  logl --bare ... --with file\n"
"  [ -f \"$f\" ] || continue\n"
"  $CC $CF -c \"$f\" -o \"$f.o\"; EXT=\"$EXT $f.o\"\n"
"done\n"
"# the kernel must only use baseline x86-64 + SSE2 (no VEX/AVX: QEMU qemu64 and the boot code do not enable them)\n"
"if objdump -d rt_kernel.o prog.o 2>/dev/null | grep -qE '[[:space:]]v[a-z0-9]+[[:space:]].*%[xyz]mm'; then echo \"ERROR: el compilador genero instrucciones AVX (VEX)\"; exit 1; fi\n"
"$CC -nostdlib -static -no-pie -T linker.ld -Wl,-z,max-page-size=4096 -Wl,-z,noexecstack -o kernel32_src.elf boot.o rt_kernel.o prog.o $EXT\n"
"$CC -nostdlib -static -no-pie -T linker.ld -Wl,-z,max-page-size=4096 -Wl,-z,noexecstack -o kernel.elf boot_video.o rt_kernel.o prog.o $EXT\n"
"objcopy -O elf32-i386 kernel32_src.elf kernel32.elf\n"
"echo \"built: kernel.elf kernel32.elf\"\n"
"echo \"run:   qemu-system-x86_64 -kernel kernel32.elf -serial stdio -m 128\"\n"
"if command -v grub-mkrescue >/dev/null 2>&1; then\n"
"  rm -rf iso && mkdir -p iso/boot/grub && cp kernel.elf iso/boot/kernel.elf\n"
"  printf 'set timeout=0\\nset gfxpayload=1024x768x32\\nmenuentry \"%s\" {\\n  multiboot /boot/kernel.elf\\n  boot\\n}\\n' \"$PROG\" > iso/boot/grub/grub.cfg\n"
"  grub-mkrescue -o os.iso iso >/dev/null 2>&1 && echo \"built: os.iso  (boots on BIOS and, in a VM, UEFI with the right grub modules)\" || echo \"grub-mkrescue failed (os.iso not built)\"\n"
"fi\n"},
{NULL, NULL}};
/*BARE-RT-END*/
/*BARE-CMD-BEGIN*/
static int bare_cmd(int argc, char **argv){
  const char *file = NULL, *dir = NULL; int hosted = 0, build = 0; const char *with[16]; int nwith = 0;
  for(int i = 2; i < argc; i++){
    if(!strcmp(argv[i], "-o") && i + 1 < argc) dir = argv[++i];
    else if(!strcmp(argv[i], "--hosted")) hosted = 1;
    else if(!strcmp(argv[i], "--build")) build = 1;
    else if(!strcmp(argv[i], "--with") && i + 1 < argc){ if(nwith < 16) with[nwith++] = argv[++i]; else i++; }
    else if(argv[i][0] == '-'){ fprintf(stderr, "logl --bare: unknown option %s\n", argv[i]); return 2; }
    else file = argv[i];
  }
  if(!file){
    fputs("usage: logl --bare program.log- [-o folder] [--build] [--hosted]\n"
          "  Compiles a Log- program to a freestanding x86-64 kernel (C source + boot code + build script).\n"
          "  -o folder   output folder (default: <program>_os)\n"
          "  --build     also run the C compiler: kernel.elf / kernel32.elf / os.iso (needs gcc, binutils; grub-mkrescue for the ISO)\n"
          "  --hosted    test mode: runtime for Linux instead of bare metal (builds host_run)\n", stderr);
    return 2;
  }
  char *text = readfile(file, NULL); if(!text){ fprintf(stderr, "logl --bare: cannot read %s\n", file); return 2; }
  char base[200]; { const char *b = strrchr(file, '/'); const char *b2 = strrchr(file, '\\'); if(b2 > b) b = b2; b = b ? b + 1 : file; snprintf(base, sizeof base, "%s", b); char *d = strrchr(base, '.'); if(d) *d = 0;
    for(char *c = base; *c; c++) if(!isalnum((unsigned char)*c)) *c = '_'; if(!base[0]) strcpy(base, "prog"); if(isdigit((unsigned char)base[0])) base[0] = '_'; if(!strncmp(base, "rt_", 3)) base[0] = 'p'; }
  char dd[600]; if(dir) snprintf(dd, sizeof dd, "%s", dir); else snprintf(dd, sizeof dd, "%s_os", base);
  Buf out = {0}; if(bare_emit(file, text, &out, hosted)) return 1;
  mkdir(dd, 0755);
  char p[800]; snprintf(p, sizeof p, "%s/%s.c", dd, base); if(writefile(p, out.s, out.n, "wb")){ fprintf(stderr, "logl --bare: cannot write %s\n", p); return 2; }
  for(int i = 0; BARE_FILES[i].name; i++){
    if(!hosted && !strcmp(BARE_FILES[i].name, "rt_host.c")) continue;
    if(hosted && (!strcmp(BARE_FILES[i].name, "rt_kernel.c") || !strcmp(BARE_FILES[i].name, "boot.S") || !strcmp(BARE_FILES[i].name, "linker.ld") || !strcmp(BARE_FILES[i].name, "font.h") || !strcmp(BARE_FILES[i].name, "build.sh"))) continue;
    snprintf(p, sizeof p, "%s/%s", dd, BARE_FILES[i].name); writefile(p, BARE_FILES[i].data, strlen(BARE_FILES[i].data), "wb");
#ifndef _WIN32
    if(strstr(BARE_FILES[i].name, ".sh")) chmod(p, 0755);
#endif
  }
  for(int i = 0; i < nwith; i++){
    size_t wn = 0; char *wd = readfile(with[i], &wn); if(!wd){ fprintf(stderr, "logl --bare: cannot read %s\n", with[i]); return 2; }
    const char *wb = strrchr(with[i], '/'); const char *wb2 = strrchr(with[i], '\\'); if(wb2 > wb) wb = wb2; wb = wb ? wb + 1 : with[i];
    snprintf(p, sizeof p, "%s/ext_%s", dd, wb); writefile(p, wd, wn ? wn : strlen(wd), "wb");
  }
  printf("Log- -> C: %s/%s.c (%s)\n", dd, base, hosted ? "hosted test runtime" : "bare-metal x86-64");
  if(build){
    char cmd[2000];
    if(hosted) snprintf(cmd, sizeof cmd, "cc -std=gnu11 -O1 -w -I'%s' -o '%s/host_run' '%s/%s.c' '%s/rt_host.c' $(ls '%s'/ext_*.c 2>/dev/null) -lm", dd, dd, dd, base, dd, dd);
    else snprintf(cmd, sizeof cmd, "PROG='%s' sh '%s/build.sh'", base, dd);
    int rc = system(cmd); if(rc){ fprintf(stderr, "logl --bare: the build failed (%d)\n", rc); return 1; }
  } else if(!hosted) printf("Next: sh %s/build.sh   then   qemu-system-x86_64 -kernel %s/kernel32.elf -serial stdio -m 128\n", dd, dd);
  return 0;
}
/*BARE-CMD-END*/
static int logl_main(int argc, char **argv){
  const char *file = NULL, *root = NULL, *lang = "log+"; int init_ = 0; int check = 0, strict = 0, repl_ = 0, ansi = -1;
  S.argv0 = argv[0]; if(getenv("LOGL_NO_BROWSER")) S.nobrowser = 1; if(getenv("LOGL_NO_BYTECODE")) g_bc = 0;
  if(argc > 1 && !strcmp(argv[1], "pkg")) return pkg_cmd(argc, argv);
  if(argc > 1 && !strcmp(argv[1], "--bare")) return bare_cmd(argc, argv);
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
  { HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE); DWORD md;
    if(GetConsoleMode(ho, &md)) SetConsoleMode(ho, md | 0x0004); }   /* colores ANSI */
#endif
  for(int i = 1; i < argc; i++){
    const char *a = argv[i];
    if(!strcmp(a, "--png") && i + 1 < argc) S.png = argv[++i];
    else if(!strcmp(a, "--no-wait")) S.nowait = 1;
    else if(!strcmp(a, "--check")) check = 1;
    else if(!strcmp(a, "--root") && i + 1 < argc) root = argv[++i];
    else if(!strcmp(a, "--show")) S.show_end = 1;
    else if(!strcmp(a, "--ansi")) ansi = 1; else if(!strcmp(a, "--plain")) ansi = 0;
    else if(!strcmp(a, "--strict")) strict = 1; else if(!strcmp(a, "--repl")) repl_ = 1;
    else if(!strcmp(a, "--lang") && i + 1 < argc) lang = argv[++i];
    else if(!strcmp(a, "--hw")) S.hw = 1;
    else if(!strcmp(a, "--allow-raw")) S.allowraw = 1;
    else if(!strcmp(a, "--allow-disk")) S.allow_disk = 1;
    else if(!strcmp(a, "--allow-pins")) S.allow_pins = 1;
    else if(!strcmp(a, "--allow-os")) S.allow_os = 1;
    else if(!strcmp(a, "--allow-ffi")) S.allow_ffi = 1;
    else if(!strcmp(a, "--allow-net")) S.allow_net = 1;   /* reserved: used by Net:/Http: (part 1C) */
    else if(!strcmp(a, "--fake-gpio")){ S.hw = 1; S.fakegpio = 1; }   /* real-hardware code path on a GPIO simulated in RAM: for tests */
    else if(!strcmp(a, "--allow-all")) S.allow_disk = S.allow_pins = S.allow_net = S.allowraw = S.allow_os = S.allow_ffi = 1;
    else if(!strcmp(a, "--ram") && i + 1 < argc){ long kb = atol(argv[++i]); if(kb < 1) kb = 1; if(kb > 1048576) kb = 1048576; S.memsz = (size_t)kb * 1024; }
    else if(!strcmp(a, "--window")) S.forcewin = 1;
    else if(!strncmp(a, "--window=", 9)){ S.forcewin = 1; const char *v = a + 9; S.winmode = !strcmp(v, "native") ? 1 : !strcmp(v, "browser") ? 2 : 0; if(strcmp(v, "native") && strcmp(v, "browser") && strcmp(v, "auto")){ fprintf(stderr, "--window= expects native, browser or auto\n"); return 2; } }
    else if(!strcmp(a, "--init")) init_ = 1;
    else if(!strcmp(a, "--kiosk")) S.kiosk = 1;
    else if(!strcmp(a, "--no-window")) S.nowin = 1;
    else if(!strcmp(a, "--no-browser")) S.nobrowser = 1;
    else if(!strcmp(a, "--no-bytecode")) g_bc = 0;   /* v2.2: use the old tree-walking interpreter (reference engine, for comparing) */
    else if(!strcmp(a, "--port") && i + 1 < argc) S.port = atoi(argv[++i]);
    else if(!strcmp(a, "-v") || !strcmp(a, "--version")){ puts("logl " LOGL_VERSION); return 0; }
    else if(!strcmp(a, "-h") || !strcmp(a, "--help")){ usage(); return 0; }
    else if(a[0] == '-'){ fprintf(stderr, "unknown option: %s\n", a); return 2; }
    else file = a;
  }
#ifndef _WIN32
  if(getpid() == 1 || getenv("LOGL_INIT")) init_ = 1;
  if(init_){ os_init_setup(); if(!file) file = os_default_init(); if(!file) fputs("init: no boot program (looked for /init.logall, /init.log+, /init.log-; or logl.init=PATH on the kernel command line)\n", stderr); }
#endif
#ifdef _WIN32
  if(file) fixslash((char *)file);
  if(root) fixslash((char *)root);
  if(S.png) fixslash(S.png);
#endif
  Th th0; memset(&th0, 0, sizeof th0); th0.retv = Vu(); T = &th0; jmp_buf jb0; th0.jb = &jb0;
  pthread_mutex_lock(&GIL); signal(SIGINT, sigint);
#ifdef SIGTERM
  signal(SIGTERM, sigint);   /* v2.1: kill / systemd stop also end the program cleanly, so safe outputs are applied */
#endif
#ifdef SIGHUP
  signal(SIGHUP, sigint);
#endif
#ifdef SIGPIPE
  signal(SIGPIPE, SIG_IGN);
#endif
#ifndef _WIN32
  if(os_initmode) os_init_signals();
#endif
  char cwd[4096]; if(!getcwd(cwd, sizeof cwd)) strcpy(cwd, ".");
#ifdef _WIN32
  fixslash(cwd);
#endif
  if(root) S.root_dir = xs(root);
  else if(file){ char *d = pdirname(file); if(!*d){ free(d); d = xs("."); } S.root_dir = d; } else S.root_dir = xs(cwd);
  S.path = xs(""); S.ansi = ansi >= 0 ? ansi : (isatty(1) && !getenv("NO_COLOR")); S.showfirst = 1; S.t0 = now();
  rngs ^= (ull)(now() * 1e9) * 2654435761ULL + (ull)time(NULL) + (ull)getpid(); if(!rngs) rngs = 1;
  if(!S.memsz) S.memsz = 65536;
  S.MEM = calloc(S.memsz, 1); if(!S.MEM){ fputs("out of memory\n", stderr); return 3; }
  math_init(); S.queues = Vd(); S.locks = Vd(); S.root = scope_new(NULL); dset(S.root->v, "keys", Vd());
  sdecl(S.root, "mb", Vn(0), -1); sdecl(S.root, "mx", Vn(0), -1); sdecl(S.root, "my", Vn(0), -1); sdecl(S.root, "key", Vs(""), -1);
  S.vdpath = pjoin(S.root_dir, "logdisk.json"); S.stpath = pjoin(S.root_dir, "logdata.json"); S.vd = Vd();
  { char *tx = readfile(S.vdpath, NULL); if(tx){ int err; Val v = jparse(tx, &err); if(!err && v.t == T_DICT){ vdrop(S.vd); S.vd = v; } free(tx); } }
  if(repl_ || !file){ repl(lang); return 0; }
  size_t n; struct stat fst; int isdir = !stat(file, &fst) && S_ISDIR(fst.st_mode);
  char *src = isdir ? NULL : readfile(file, &n);
  if(!src){
    int en = errno;
    if(isdir) fprintf(stderr, "could not open '%s': it is a folder, not a file\n", file);
    else if(en == ENOENT){
      fprintf(stderr, "could not open '%s': file not found (looked in: %s)\n", file, getcwd(cwd, sizeof cwd) ? cwd : ".");
      fputs("tip: on Windows, make sure the file is not really named 'name.log+.txt' (enable View > File name extensions in Explorer)\n", stderr);
    } else fprintf(stderr, "could not open '%s': %s\n", file, strerror(en));
    return 2;
  }
  DV E = {0}, W = {0}; SL *nodes = calloc(1, sizeof(SL)); const char *bn = strrchr(file, '/'); bn = bn ? bn + 1 : file;
  ChkSt cs = {0};
  if(parse(src, bn, &E, &W, nodes)) chk(nodes, &E, &W, &cs);
  if(strict){ for(int i = 0; i < W.n; i++) dpush(&E, W.v[i].n, W.v[i].m); W.n = 0; }
  dprint(&W, "WARNING", 0); dprint(&E, "ERROR", 0);
  if(E.n){ printf("Compilation aborted: %d error(s)\n", E.n); return 1; }
  printf("Compiled with no errors (%d warning(s)).\n", W.n); fflush(stdout);
  if(check) return 0;
  S.autowin = !S.nowin && !S.png && !S.show_end && !has_show(nodes);
  int r = run_nodes(nodes);
  finish_run();
  if(r == 1 || S.gotint){ puts(S.gotint ? "\nSTOPPED" : "STOPPED"); return 0; }
  if(r == 2){
    const char *e = T->err; if(e[0] == 'l' && e[1] == '.'){ const char *q = e + 2; while(isdigit((unsigned char)*q)) q++; if(q > e + 2 && q[0] == ':'){ printf("ERROR %s\n", e); return 2; } }
    printf("ERROR %s\n", e); return 2;
  }
  puts("FINISHED"); return 0;
}

int main(int argc, char **argv){
  int rc = logl_main(argc, argv);
#ifndef _WIN32
  if(os_initmode) os_init_after(rc);
#endif
  return rc;
}
