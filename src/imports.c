#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "jni_shim.h"
#include "so_util.h"

extern int bully_screen_w(void);
extern int bully_screen_h(void);
extern void bully_swap_buffers(void);
extern void *NVThreadGetCurrentJNIEnv(void);

static int *bionic___errno(void) {
  extern int *__errno_location(void);
  return __errno_location();
}
static size_t b_strlen_chk(const char *s, size_t n) {
  (void)n;
  return strlen(s);
}
static char *b_strrchr_chk(const char *s, int c, size_t n) {
  (void)n;
  return strrchr(s, c);
}
static char *b_strchr_chk(const char *s, int c, size_t n) {
  (void)n;
  return strchr(s, c);
}
static char *b_strncpy_chk2(char *d, const char *s, size_t n, size_t dn,
                            size_t sn) {
  (void)dn;
  (void)sn;
  return strncpy(d, s, n);
}

static void b_assert2(const char *f, int l, const char *fn, const char *e) {
  fprintf(stderr, "assert: %s:%d %s: %s\n", f, l, fn, e);
  abort();
}

static int b_android_log(int prio, const char *tag, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "[ALOG:%d %s] ", prio, tag ? tag : "?");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  return 0;
}

static void b_set_abort_message(const char *m) {
  fprintf(stderr, "[abort_msg] %s\n", m ? m : "?");
}

static int b_system_property_get(const char *name, char *value) {
  if (!value)
    return 0;
  value[0] = 0;
  if (name) {
    const char *e = NULL;
    if (!strcmp(name, "ro.product.model"))
      e = getenv("GTASA_DEV_MODEL");
    else if (!strcmp(name, "ro.product.manufacturer"))
      e = getenv("GTASA_DEV_MANUF");
    else if (!strcmp(name, "ro.board.platform") || !strcmp(name, "ro.hardware"))
      e = getenv("GTASA_DEV_BOARD");
    if (e && *e) {
      strncpy(value, e, 91);
      value[91] = 0;
      return (int)strlen(value);
    }
  }
  return 0;
}

static char bionic_sF[3][512];
static FILE *map_sF(void *fp) {
  if (fp == (void *)&bionic_sF[0])
    return stdin;
  if (fp == (void *)&bionic_sF[1])
    return stdout;
  if (fp == (void *)&bionic_sF[2])
    return stderr;
  return (FILE *)fp;
}

static int w_fprintf(void *fp, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = vfprintf(map_sF(fp), fmt, ap);
  va_end(ap);
  return r;
}
static int w_vfprintf(void *fp, const char *fmt, va_list ap) {
  return vfprintf(map_sF(fp), fmt, ap);
}
static size_t w_fwrite(const void *p, size_t s, size_t n, void *fp) {
  return fwrite(p, s, n, map_sF(fp));
}
static int w_fputs(const char *str, void *fp) { return fputs(str, map_sF(fp)); }
static int w_fputc(int c, void *fp) { return fputc(c, map_sF(fp)); }
static int w_fflush(void *fp) { return fflush(fp ? map_sF(fp) : NULL); }

static unsigned char ctype_tab[1 + 256];
static void ctype_init(void) {
  for (int c = 0; c < 256; c++) {
    unsigned char f = 0;
    if (isupper(c))
      f |= 0x01;
    if (islower(c))
      f |= 0x02;
    if (isdigit(c))
      f |= 0x04;
    if (isspace(c))
      f |= 0x08;
    if (ispunct(c))
      f |= 0x10;
    if (iscntrl(c))
      f |= 0x20;
    if (isxdigit(c))
      f |= 0x40;
    if (c == ' ')
      f |= 0x80;
    ctype_tab[1 + c] = f;
  }
}

#ifndef ASSET_DIR
#define ASSET_DIR "assets"
#endif

FILE *ci_fopen(const char *root, const char *rel) {
  char full[1024];
  snprintf(full, sizeof full, "%s/%s", root, rel);
  FILE *fp = fopen(full, "rb");
  if (fp)
    return fp;

  char cur[1024];
  snprintf(cur, sizeof cur, "%s", root);
  const char *p = rel;
  while (*p) {
    while (*p == '/')
      p++;
    if (!*p)
      break;
    const char *slash = strchr(p, '/');
    size_t clen = slash ? (size_t)(slash - p) : strlen(p);
    char comp[256];
    if (clen == 0 || clen >= sizeof comp)
      return NULL;
    memcpy(comp, p, clen);
    comp[clen] = 0;
    char child[1024];
    snprintf(child, sizeof child, "%s/%s", cur, comp);

    struct stat st;
    if (stat(child, &st) == 0) {
      memcpy(cur, child, sizeof cur);
    } else {
      DIR *d = opendir(cur);
      if (!d)
        return NULL;
      struct dirent *e;
      int found = 0;
      while ((e = readdir(d))) {
        if (strcasecmp(e->d_name, comp) == 0) {
          char nxt[1024];
          snprintf(nxt, sizeof nxt, "%s/%s", cur, e->d_name);
          memcpy(cur, nxt, sizeof cur);
          found = 1;
          break;
        }
      }
      closedir(d);
      if (!found)
        return NULL;
    }
    if (!slash)
      break;
    p = slash + 1;
  }
  return fopen(cur, "rb");
}

static FILE *w_fopen(const char *path, const char *mode) {
  static FILE *(*real)(const char *, const char *) = NULL;
  if (!real)
    real = dlsym(RTLD_DEFAULT, "fopen");
  FILE *f = real ? real(path, mode) : NULL;

  if (!f && real && path && mode && mode[0] == 'r' &&
      strncmp(path, "assets/", 7) != 0) {
    char alt[1024];
    snprintf(alt, sizeof(alt), "assets/%s", path);
    f = real(alt, mode);
  }
  return f;
}

typedef struct {
  FILE *fp;
  long len;
} AAsset;

static void *am_fromJava(void *env, void *obj) {
  (void)env;
  (void)obj;
  return (void *)0xA55E7;
}

static void *aa_open(void *mgr, const char *path, int mode) {
  (void)mgr;
  (void)mode;
  FILE *fp = ci_fopen(ASSET_DIR, path);
  if (!fp)
    fp = ci_fopen(".", path);
  if (!fp) {
    fprintf(stderr, "[asset] MISSING %s\n", path);
    return NULL;
  }

  AAsset *a = calloc(1, sizeof(AAsset));
  a->fp = fp;
  fseek(fp, 0, SEEK_END);
  a->len = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  return a;
}

static int aa_read(void *h, void *buf, size_t n) {
  AAsset *a = h;
  return a ? fread(buf, 1, n, a->fp) : -1;
}
static long aa_seek64(void *h, long off, int wh) {
  AAsset *a = h;
  if (!a)
    return -1;
  fseek(a->fp, off, wh);
  return ftell(a->fp);
}
static long aa_getLength64(void *h) {
  AAsset *a = h;
  return a ? a->len : 0;
}
static long aa_getRemainingLength64(void *h) {
  AAsset *a = h;
  return a ? a->len - ftell(a->fp) : 0;
}
static void aa_close(void *h) {
  AAsset *a = h;
  if (a) {
    fclose(a->fp);
    free(a);
  }
}

static int stat_at(const char *path, void *buf, int flag) {
  int r = syscall(SYS_newfstatat, AT_FDCWD, path, buf, flag);
  if (r != 0 && path && strncmp(path, "assets/", 7) != 0) {
    char alt[1024];
    snprintf(alt, sizeof(alt), "assets/%s", path);
    r = syscall(SYS_newfstatat, AT_FDCWD, alt, buf, flag);
  }
  return r;
}

static int my_stat(const char *path, void *buf) {
  return stat_at(path, buf, 0);
}
static int my_lstat(const char *path, void *buf) {
  return stat_at(path, buf, AT_SYMLINK_NOFOLLOW);
}
static int my_fstatat(int dfd, const char *path, void *buf, int flag) {
  if (dfd == AT_FDCWD)
    return stat_at(path, buf, flag);
  return syscall(SYS_newfstatat, dfd, path, buf, flag);
}
static int my_fstat(int fd, void *buf) { return syscall(SYS_fstat, fd, buf); }

static void *aw_fromSurface(void *env, void *surface) {
  (void)env;
  (void)surface;
  return (void *)0xAA11;
}
static int aw_setBuffersGeometry(void *w, int x, int y, int f) {
  (void)w;
  (void)x;
  (void)y;
  (void)f;
  return 0;
}
static int aw_getWidth(void *w) {
  (void)w;
  return bully_screen_w();
}
static int aw_getHeight(void *w) {
  (void)w;
  return bully_screen_h();
}
static void aw_release(void *w) { (void)w; }

static unsigned w_eglSwapBuffers(void *dpy, void *surf) {
  (void)dpy;
  (void)surf;
  bully_swap_buffers();
  return 1;
}
static const unsigned char *w_glGetString(unsigned name) {
  static const unsigned char *(*real)(unsigned) = NULL;
  if (!real)
    real = dlsym(RTLD_DEFAULT, "glGetString");

  // 0x1F01 = GL_RENDERER, 0x1F00 = GL_VENDOR
  if (name == 0x1F01) {
    const char *e = getenv("GTASA_GPU_RENDERER");
    if (e && *e)
      return (const unsigned char *)e;
  }
  if (name == 0x1F00) {
    const char *e = getenv("GTASA_GPU_VENDOR");
    if (e && *e)
      return (const unsigned char *)e;
  }

  const unsigned char *r = real ? real(name) : NULL;
  return r ? r : (const unsigned char *)"";
}

static void *gl_proc2(const char *core, const char *ext) {
  void *(*gpa)(const char *) = dlsym(RTLD_DEFAULT, "eglGetProcAddress");
  void *p = gpa ? gpa(core) : NULL;
  if (!p && gpa && ext)
    p = gpa(ext);
  if (!p)
    p = dlsym(RTLD_DEFAULT, core);
  if (!p && ext)
    p = dlsym(RTLD_DEFAULT, ext);
  return p;
}

static void (*r_glGenVAO)(int, unsigned *) = NULL;
static void my_glGenVertexArrays(int n, unsigned *a) {
  if (!r_glGenVAO)
    r_glGenVAO = gl_proc2("glGenVertexArrays", "glGenVertexArraysOES");
  if (r_glGenVAO)
    r_glGenVAO(n, a);
  else if (a)
    for (int i = 0; i < n; i++)
      a[i] = 0;
}
static void (*r_glBindVAO)(unsigned) = NULL;
static void my_glBindVertexArray(unsigned a) {
  if (!r_glBindVAO)
    r_glBindVAO = gl_proc2("glBindVertexArray", "glBindVertexArrayOES");
  if (r_glBindVAO)
    r_glBindVAO(a);
}
static void (*r_glDelVAO)(int, const unsigned *) = NULL;
static void my_glDeleteVertexArrays(int n, const unsigned *a) {
  if (!r_glDelVAO)
    r_glDelVAO = gl_proc2("glDeleteVertexArrays", "glDeleteVertexArraysOES");
  if (r_glDelVAO)
    r_glDelVAO(n, a);
}
static void (*r_glDrawBuffers)(int, const unsigned *) = NULL;
static void my_glDrawBuffers(int n, const unsigned *b) {
  if (!r_glDrawBuffers)
    r_glDrawBuffers = gl_proc2("glDrawBuffers", "glDrawBuffersEXT");
  if (r_glDrawBuffers)
    r_glDrawBuffers(n, b);
}

static void b_stack_chk_fail(void) {
  fprintf(stderr, "[stack_chk_fail] Ignoring TLS mismatch false-positive\n");
}

static void tl_noop(void) {}

void bully_imports_init(void) { ctype_init(); }

DynLibFunction bully_stub_table[] = {
    {"__stack_chk_fail", (uintptr_t)b_stack_chk_fail},
    {"eglSwapBuffers", (uintptr_t)w_eglSwapBuffers},

    {"__errno", (uintptr_t)bionic___errno},
    {"__assert2", (uintptr_t)b_assert2},
    {"__strlen_chk", (uintptr_t)b_strlen_chk},
    {"__strrchr_chk", (uintptr_t)b_strrchr_chk},
    {"__strchr_chk", (uintptr_t)b_strchr_chk},
    {"__strncpy_chk2", (uintptr_t)b_strncpy_chk2},
    {"__android_log_print", (uintptr_t)b_android_log},
    {"android_set_abort_message", (uintptr_t)b_set_abort_message},
    {"__system_property_get", (uintptr_t)b_system_property_get},
    {"__sF", (uintptr_t)bionic_sF},
    {"fprintf", (uintptr_t)w_fprintf},
    {"vfprintf", (uintptr_t)w_vfprintf},
    {"fwrite", (uintptr_t)w_fwrite},
    {"fputs", (uintptr_t)w_fputs},
    {"fputc", (uintptr_t)w_fputc},
    {"fflush", (uintptr_t)w_fflush},
    {"_ctype_", (uintptr_t)(ctype_tab + 1)},

    {"ANativeWindow_fromSurface", (uintptr_t)aw_fromSurface},
    {"ANativeWindow_setBuffersGeometry", (uintptr_t)aw_setBuffersGeometry},
    {"ANativeWindow_getWidth", (uintptr_t)aw_getWidth},
    {"ANativeWindow_getHeight", (uintptr_t)aw_getHeight},
    {"ANativeWindow_release", (uintptr_t)aw_release},

    {"AAssetManager_fromJava", (uintptr_t)am_fromJava},
    {"AAssetManager_open", (uintptr_t)aa_open},
    {"AAsset_read", (uintptr_t)aa_read},
    {"AAsset_seek64", (uintptr_t)aa_seek64},
    {"AAsset_getLength64", (uintptr_t)aa_getLength64},
    {"AAsset_getRemainingLength64", (uintptr_t)aa_getRemainingLength64},
    {"AAsset_seek", (uintptr_t)aa_seek64},
    {"AAsset_getLength", (uintptr_t)aa_getLength64},
    {"AAsset_getRemainingLength", (uintptr_t)aa_getRemainingLength64},
    {"AAsset_close", (uintptr_t)aa_close},

    {"glGetString", (uintptr_t)w_glGetString},
    {"glGenVertexArrays", (uintptr_t)my_glGenVertexArrays},
    {"glBindVertexArray", (uintptr_t)my_glBindVertexArray},
    {"glDeleteVertexArrays", (uintptr_t)my_glDeleteVertexArrays},
    {"glDrawBuffers", (uintptr_t)my_glDrawBuffers},

    {"fopen", (uintptr_t)w_fopen},
    {"stat", (uintptr_t)my_stat},
    {"lstat", (uintptr_t)my_lstat},
    {"fstat", (uintptr_t)my_fstat},
    {"fstatat", (uintptr_t)my_fstatat},
    {"stat64", (uintptr_t)my_stat},
    {"lstat64", (uintptr_t)my_lstat},
    {"fstat64", (uintptr_t)my_fstat},
    {"fstatat64", (uintptr_t)my_fstatat},

    {"_ZTH7gString", (uintptr_t)tl_noop},
    {"_ZTH8gString2", (uintptr_t)tl_noop},
    {"_ZTHN10ALCcontext13sLocalContextE", (uintptr_t)tl_noop},
    {"_Z24NVThreadGetCurrentJNIEnvv", (uintptr_t)NVThreadGetCurrentJNIEnv},
};

const int bully_stub_count =
    sizeof(bully_stub_table) / sizeof(bully_stub_table[0]);
