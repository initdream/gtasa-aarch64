#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include "so_util.h"

#define CXX_SO  "libc++_shared.so"
#define GAME_SO "libGTASA.so"
#define CXX_HEAP_MB  48
#define GAME_HEAP_MB 128

int mod_game, mod_cxx;

__attribute__((used, aligned(16))) _Thread_local char g_bionic_guard_pad[256];

extern DynLibFunction bully_stub_table[];
extern const int bully_stub_count;
extern DynLibFunction revc_pthread_table[];
extern const int revc_pthread_count;
extern DynLibFunction gtasa_stub_table[];
extern const int gtasa_stub_count;

extern void bully_imports_init(void);
extern void jni_load(void);

static DynLibFunction *g_base;
static int g_base_n;

static void build_base_table(void) {
  g_base_n = bully_stub_count + revc_pthread_count;
  g_base = malloc(sizeof(DynLibFunction) * g_base_n);
  memcpy(g_base, bully_stub_table, sizeof(DynLibFunction) * bully_stub_count);
  memcpy(g_base + bully_stub_count, revc_pthread_table, sizeof(DynLibFunction) * revc_pthread_count);
}

static void crash_handler(int sig, siginfo_t *info, void *uc) {
  uintptr_t tb = (uintptr_t)text_base;
  uintptr_t fault = (uintptr_t)info->si_addr;
  fprintf(stderr, "\n=== CRASH sig=%d addr=%p ===\n", sig, info->si_addr);
  if (tb && fault >= tb && fault < tb + text_size)
    fprintf(stderr, "  libGame+0x%lx\n", (unsigned long)(fault - tb));
  _exit(128 + sig);
}

static void install_crash_handler(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_handler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
}

static void preload_device_libs(void) {
  static const char *libs[] = {
    "libSDL2-2.0.so.0", "libGLESv2.so", "libEGL.so",
    "libopenal.so.1", "libmpg123.so.0", "libm.so.6", NULL,
  };
  for (int i = 0; libs[i]; i++) {
    void *h = dlopen(libs[i], RTLD_NOW | RTLD_GLOBAL);
    fprintf(stderr, "preload: %s %s\n", libs[i], h ? "OK" : dlerror());
  }
}

static void load_module(const char *name, int heap_mb, DynLibFunction *tbl, int n) {
  size_t hs = (size_t)heap_mb * 1024 * 1024;
  void *heap = mmap(NULL, hs, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (heap == MAP_FAILED) { fprintf(stderr, "mmap %d MB failed (%s)\n", heap_mb, name); exit(1); }

  fprintf(stderr, "== loading %s (heap %p, %d MB) ==\n", name, heap, heap_mb);
  if (so_load(name, heap, hs) < 0) { fprintf(stderr, "so_load(%s) failed\n", name); exit(1); }
  if (so_relocate() < 0) { fprintf(stderr, "so_relocate(%s) failed\n", name); exit(1); }

  so_resolve(tbl, n, 0);
  so_finalize();
  so_flush_caches();
  so_execute_init_array();
}

int main(int argc, char *argv[]) {
  (void)argc; (void)argv;
  { volatile char c = g_bionic_guard_pad[0]; (void)c; } /* Anchor TLS pad */

  install_crash_handler();
  fprintf(stderr, "=== GTA San Andreas Android so-loader ===\n");

  bully_imports_init();
  preload_device_libs();
  build_base_table();

  load_module(CXX_SO, CXX_HEAP_MB, g_base, g_base_n);
  int cxx_n = 0;
  DynLibFunction *cxx_tbl = so_snapshot_symbols(&cxx_n);

  int comb_n = g_base_n + cxx_n + gtasa_stub_count;
  DynLibFunction *comb = malloc(sizeof(DynLibFunction) * comb_n);
  memcpy(comb, g_base, sizeof(DynLibFunction) * g_base_n);
  memcpy(comb + g_base_n, cxx_tbl, sizeof(DynLibFunction) * cxx_n);
  memcpy(comb + g_base_n + cxx_n, gtasa_stub_table, sizeof(DynLibFunction) * gtasa_stub_count);

  load_module(GAME_SO, GAME_HEAP_MB, comb, comb_n);

  fprintf(stderr, "=== executing jni_load (driver) ===\n");
  jni_load();

  return 0;
}
