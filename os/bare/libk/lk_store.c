/* libk store: keeps the files under /mis/ and /datos/ on the first disk, so they survive a reboot.
   Format: sector 0 = "LOGLDSK1"; from sector 1 a LOG of records (header 32 bytes + path + data, padded to 512 bytes).
   A later record for the same path replaces the earlier one; kind 2 deletes.  Records are numbered (seq) so that old garbage after a compaction is never taken for data;
   a record whose checksum fails (a write cut by a power-off) ends the log.  A disk that is neither blank nor ours is NEVER touched. */
#include "lk.h"
#include <string.h>

#define SEC 512u
#define MAGIC 0x4C4F4752u
typedef struct { uint32_t magic, kind, plen, dlen; uint64_t seq; uint32_t crc, pad; } RH;
static uint64_t total, head, seq, live_n; static int mounted;
static uint32_t crct[256]; static int crc_init;
static uint32_t crc32(uint32_t c, const void *p, size_t n){
  if(!crc_init){ for(uint32_t i = 0; i < 256; i++){ uint32_t v = i; for(int k = 0; k < 8; k++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1; crct[i] = v; } crc_init = 1; }
  const unsigned char *b = p; c = ~c; while(n--) c = crct[(c ^ *b++) & 255] ^ (c >> 8); return ~c;
}
static void say(const char *s){ hal_write(1, s, strlen(s)); }
static void sayn(const char *a, unsigned long long v, const char *b){ char t[24]; int i = 23; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while(v); say(a); say(t + i); say(b); }
static int persistent(const char *p){ return !strncmp(p, "/mis/", 5) || !strncmp(p, "/datos/", 7); }
static uint32_t rec_crc(const RH *h, const char *path, const void *data){ RH t = *h; t.crc = 0; uint32_t c = crc32(0, &t, sizeof t); c = crc32(c, path, h->plen); return crc32(c, data, h->dlen); }
static unsigned rec_sectors(size_t plen, size_t dlen){ return (unsigned)((sizeof(RH) + plen + dlen + SEC - 1) / SEC); }

static int raw_append(int kind, const char *path, const void *data, size_t n){
  size_t pl = strlen(path); unsigned ns = rec_sectors(pl, n); if(head + ns > total) return -1;
  unsigned char *b = lk_pmalloc((size_t)ns * SEC); if(!b) return -2; memset(b, 0, (size_t)ns * SEC);
  RH h; memset(&h, 0, sizeof h); h.magic = MAGIC; h.kind = (uint32_t)kind; h.plen = (uint32_t)pl; h.dlen = (uint32_t)n; h.seq = seq + 1; h.crc = rec_crc(&h, path, data);
  memcpy(b, &h, sizeof h); memcpy(b + sizeof h, path, pl); if(n) memcpy(b + sizeof h + pl, data, n);
  int r = hal_disk_rw(1, head, ns, b); lk_pfree(b); if(r) return -3; head += ns; seq++; return 0;
}
static int terminate(void){ if(head >= total) return 0; unsigned char z[SEC]; memset(z, 0, SEC); return hal_disk_rw(1, head, 1, z); }

static int cp_fail;
static void cp_one(const char *path, const void *data, size_t n){ if(cp_fail || !persistent(path)) return; if(raw_append(1, path, data, n)) cp_fail = 1; }
static void compact(void){
  say("[disk] compactando...\n"); head = 1; cp_fail = 0; libk_fs_dump(cp_one); if(cp_fail) say("[disk] ERROR: el disco no alcanza para todos los archivos\n"); terminate();
}
static void store_cb(int kind, const char *path, const void *data, size_t n){
  if(!mounted || !persistent(path)) return;
  unsigned ns = rec_sectors(strlen(path), kind == 1 ? n : 0);
  if(head + ns > total){ compact(); return; }   /* the compaction wrote everything that is in RAM now (a removed file is already gone) */
  int r = raw_append(kind, path, kind == 1 ? data : "", kind == 1 ? n : 0);
  if(r) say("[disk] ERROR al guardar\n"); else if(kind == 1) sayn("[disk] guardado ", n, " bytes\n"); else say("[disk] borrado\n");
}

int libk_store_mount(void){
  if(!hal_disk_open(&total) || total < 64) return -1;
  unsigned char s0[SEC]; if(hal_disk_rw(0, 0, 1, s0)) return -1;
  if(memcmp(s0, "LOGLDSK1", 8)){
    unsigned char z[SEC];
    for(unsigned i = 0; i < 64; i++){ if(hal_disk_rw(0, i, 1, z)) return -1; for(unsigned k = 0; k < SEC; k++) if(z[k]) return -2; }
    memset(s0, 0, SEC); memcpy(s0, "LOGLDSK1", 8); if(hal_disk_rw(1, 0, 1, s0)) return -3; head = 1; seq = 0; terminate(); say("[disk] disco nuevo: formateado\n");
  } else {
    head = 1; seq = 0; live_n = 0; int first = 1;
    for(;;){
      if(head >= total) break; unsigned char h0[SEC]; if(hal_disk_rw(0, head, 1, h0)) break; RH h; memcpy(&h, h0, sizeof h);
      if(h.magic != MAGIC || h.plen == 0 || h.plen > 1024 || h.dlen > ((uint32_t)256 << 20) || (h.kind != 1 && h.kind != 2)) break;
      if(!first && h.seq != seq + 1) break;
      unsigned ns = rec_sectors(h.plen, h.dlen); if(head + ns > total) break;
      unsigned char *b = lk_pmalloc((size_t)ns * SEC); if(!b) break; if(hal_disk_rw(0, head, ns, b)){ lk_pfree(b); break; }
      char *path = (char *)b + sizeof(RH); const void *data = path + h.plen; char pc[1100]; memcpy(pc, path, h.plen); pc[h.plen] = 0;
      if(rec_crc(&h, pc, data) != h.crc){ lk_pfree(b); break; }
      if(h.kind == 1){ libk_fs_put(pc, data, h.dlen); live_n++; } else libk_fs_del(pc);
      lk_pfree(b); head += ns; seq = h.seq; first = 0;
    }
    sayn("[disk] restaurados ", live_n, " registros; "); sayn("usado ", head * SEC / 1024, " KB de "); sayn("", total * SEC / 1024 / 1024, " MB\n");
    if(head * 2 > total) compact();
  }
  mounted = 1; libk_persist_cb = store_cb; return 0;
}
