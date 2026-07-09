#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jni_shim.h"
#include "so_util_x64.h"
#include "util.h"

extern void bully_swap_buffers(void);
extern int bully_screen_w(void);
extern int bully_screen_h(void);
extern int bully_init_gl(void);
extern int bully_make_current(void);
extern void bully_release_current(void);

#define DATA_PATH "."

enum {
  UNKNOWN = 0,
  INIT_EGL_AND_GLES2,
  SWAP_BUFFERS,
  MAKE_CURRENT,
  UN_MAKE_CURRENT,
  SHARE_TEXT,
  SHARE_IMAGE,
  HAS_APP_LOCAL_VALUE,
  GET_APP_LOCAL_VALUE,
  SET_APP_LOCAL_VALUE,
  GET_PARAMETER,
  FILE_GET_ARCHIVE_NAME,
  DELETE_FILE,
  GET_DEVICE_INFO,
  GET_DEVICE_TYPE,
  GET_DEVICE_LOCALE,
  GET_GAMEPAD_TYPE,
  GET_GAMEPAD_BUTTONS,
  GET_GAMEPAD_AXIS,
  ROCKSTAR_SHOW_INITIAL,
  ROCKSTAR_SHOW_GATE,
};

static struct {
  const char *name;
  int id;
} method_ids[] = {
    {"rockstarShowInitial", ROCKSTAR_SHOW_INITIAL},
    {"rockstarShowGate", ROCKSTAR_SHOW_GATE},
    {"InitEGLAndGLES2", INIT_EGL_AND_GLES2},
    {"swapBuffers", SWAP_BUFFERS},
    {"makeCurrent", MAKE_CURRENT},
    {"unMakeCurrent", UN_MAKE_CURRENT},
    {"hasAppLocalValue", HAS_APP_LOCAL_VALUE},
    {"getAppLocalValue", GET_APP_LOCAL_VALUE},
    {"setAppLocalValue", SET_APP_LOCAL_VALUE},
    {"getParameter", GET_PARAMETER},
    {"FileGetArchiveName", FILE_GET_ARCHIVE_NAME},
    {"DeleteFile", DELETE_FILE},
    {"GetDeviceInfo", GET_DEVICE_INFO},
    {"GetDeviceType", GET_DEVICE_TYPE},
    {"GetDeviceLocale", GET_DEVICE_LOCALE},
    {"GetGamepadType", GET_GAMEPAD_TYPE},
    {"GetGamepadButtons", GET_GAMEPAD_BUTTONS},
    {"GetGamepadAxis", GET_GAMEPAD_AXIS},
};

static char fake_vm[0x1000];
static char fake_env[0x1000];
static void *natives;
static SDL_GameController *g_pad;

int gtasa_raise(int sig) {
  void *ra = __builtin_return_address(0);
  extern void *text_base;
  unsigned long off =
      text_base ? (unsigned long)((uintptr_t)ra - (uintptr_t)text_base) : 0;
  fprintf(stderr,
          "\n[gtasa] *** GAME raise(%d) from ra=%p (libGame+0x%lx) ***\n", sig,
          ra, off);
  fflush(stderr);
  _exit(70 + sig);
}

void gtasa_abort(void) {
  void *ra = __builtin_return_address(0);
  extern void *text_base;
  unsigned long off =
      text_base ? (unsigned long)((uintptr_t)ra - (uintptr_t)text_base) : 0;
  fprintf(stderr, "\n[gtasa] *** GAME abort() from ra=%p (libGame+0x%lx) ***\n",
          ra, off);
  fflush(stderr);
  _exit(99);
}

typedef void *(*thread_entry_t)(void *);
static int (*g_real_pthread_create)(pthread_t *, const void *, thread_entry_t,
                                    void *) = NULL;

int gtasa_pthread_create(pthread_t *th, const void *attr, thread_entry_t start,
                         void *arg) {
  if (!g_real_pthread_create)
    g_real_pthread_create = (void *)dlsym(RTLD_DEFAULT, "pthread_create");

  extern void *text_base;
  uintptr_t nv =
      (uintptr_t)text_base + 0x332040; /* NVThreadSpawnProc offset in GTA SA */

  /*
   * Bypass NVThreadSpawnProc: GTA SA launches its main loop via this wrapper,
   * which relies on uninitialized Android TLS keys and causes an immediate
   * SIGSEGV. We intercept it and launch the target function (arg+8) directly on
   * a standard Linux thread.
   */
  if (text_base && (uintptr_t)start == nv && arg &&
      *(uint32_t *)nv == 0xa9bb67fau) {
    thread_entry_t entry = *(thread_entry_t *)((char *)arg + 8);
    fprintf(
        stderr,
        "[gtasa] Bypassing NVThreadSpawnProc -> launching entry=%p directly\n",
        (void *)entry);
    return g_real_pthread_create(th, attr, entry, arg);
  }
  return g_real_pthread_create(th, attr, start, arg);
}

static int GetDeviceType(void) {
  return (2048 << 6) | (3 << 2) | 0x1;
} // mem|tegra3|phone
static int swapBuffers(void) {
  bully_swap_buffers();
  return 1;
}
static int InitEGLAndGLES2(void) { return bully_init_gl(); }
static char *getAppLocalValue(char *key) {
  if (key && strcmp(key, "STORAGE_ROOT") == 0)
    return (char *)DATA_PATH;
  return NULL;
}
static int hasAppLocalValue(char *key) {
  return (key && strcmp(key, "STORAGE_ROOT") == 0) ? 1 : 0;
}
static void setAppLocalValue(char *k, char *v) {}
static char *getParameter(char *key) { return NULL; }
static char *FileGetArchiveName(int type) {
  if (type == 1)
    return (char *)"main.obb";
  if (type == 2)
    return (char *)"patch.obb";
  return NULL;
}
static int GetGamepadType(int port) {
  return port == 0 ? 8 : -1;
} // 8 = PS3 Type

static void check_exit_hotkey(void) {
  if (g_pad && SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK) &&
      SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START)) {
    fprintf(stderr, "[pad] SELECT+START -> Exiting\n");
    _exit(0);
  }
}

// GTA SA Bitmask Polling mapping
static int GetGamepadButtons(int port) {
  if (port != 0 || !g_pad)
    return 0;

  SDL_GameControllerUpdate();
  check_exit_hotkey();

  int m = 0;

  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B))
    m |= 0x1;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A))
    m |= 0x2;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y))
    m |= 0x4;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X))
    m |= 0x8;

  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START))
    m |= 0x10;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK))
    m |= 0x20;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))
    m |= 0x40; // L1
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER))
    m |= 0x80; // R1
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP))
    m |= 0x100;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN))
    m |= 0x200;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT))
    m |= 0x400;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT))
    m |= 0x800;
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSTICK))
    m |= 0x1000; // L3
  if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSTICK))
    m |= 0x2000; // R3

  return m;
}

static float GetGamepadAxis(int port, int axis) {
  if (port != 0 || !g_pad)
    return 0.0f;

  // Axis: 0=LX, 1=LY, 2=RX, 3=RY, 4=L2(Analog), 5=R2(Analog)
  SDL_GameControllerAxis sdl_ax[] = {
      SDL_CONTROLLER_AXIS_LEFTX,       SDL_CONTROLLER_AXIS_LEFTY,
      SDL_CONTROLLER_AXIS_RIGHTX,      SDL_CONTROLLER_AXIS_RIGHTY,
      SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT};

  if (axis < 0 || axis > 5)
    return 0.0f;

  float v = SDL_GameControllerGetAxis(g_pad, sdl_ax[axis]) / 32768.0f;
  return fabsf(v) > 0.25f ? v : 0.0f;
}

static int GetMethodID(void *e, void *c, const char *name, const char *sig) {
  for (unsigned i = 0; i < sizeof(method_ids) / sizeof(method_ids[0]); i++)
    if (strcmp(name, method_ids[i].name) == 0)
      return method_ids[i].id;
  return 0;
}
static int CallBooleanMethodV(void *e, void *o, int id, va_list a) {
  switch (id) {
  case INIT_EGL_AND_GLES2:
    return InitEGLAndGLES2();
  case SWAP_BUFFERS:
    return swapBuffers();
  case MAKE_CURRENT:
    return bully_make_current();
  case UN_MAKE_CURRENT:
    bully_release_current();
    return 1;
  case HAS_APP_LOCAL_VALUE:
    return hasAppLocalValue(va_arg(a, char *));
  case DELETE_FILE:
    return 0;
  }
  return 0;
}
static float CallFloatMethodV(void *e, void *o, int id, va_list a) {
  if (id == GET_GAMEPAD_AXIS) {
    int p = va_arg(a, int);
    int ax = va_arg(a, int);
    return GetGamepadAxis(p, ax);
  }
  return 0.0f;
}
static int CallIntMethodV(void *e, void *o, int id, va_list a) {
  switch (id) {
  case GET_GAMEPAD_TYPE:
    return GetGamepadType(va_arg(a, int));
  case GET_GAMEPAD_BUTTONS:
    return GetGamepadButtons(va_arg(a, int));
  case GET_DEVICE_TYPE:
    return GetDeviceType();
  }
  return 0;
}
static void *CallObjectMethodV(void *e, void *o, int id, va_list a) {
  switch (id) {
  case GET_APP_LOCAL_VALUE: {
    char *r = getAppLocalValue(va_arg(a, char *));
    return r ? r : (void *)"";
  }
  case GET_PARAMETER: {
    char *r = getParameter(va_arg(a, char *));
    return r ? r : (void *)"";
  }
  case FILE_GET_ARCHIVE_NAME: {
    char *r = FileGetArchiveName(va_arg(a, int));
    return r ? r : (void *)"";
  }
  }
  return (void *)"";
}
static void CallVoidMethodV(void *e, void *o, int id, va_list a) {
  if (id == SET_APP_LOCAL_VALUE) {
    setAppLocalValue(va_arg(a, char *), va_arg(a, char *));
  }
}

static void *FindClass(void *e, const char *n) { return (void *)0x41414141; }
static void *NewGlobalRef(void *e, void *o) {
  return o ? o : (void *)0x42424242;
}
static char *NewStringUTF(void *e, char *b) { return b ? b : (char *)""; }
static char *GetStringUTFChars(void *e, char *s, int *c) {
  if (c)
    *c = 0;
  return s ? s : (char *)"";
}

static char natives_buf[128 * 24];
static void RegisterNatives(void *e, void *cls, void *methods, int n) {
  int cn = n;
  if (cn < 0)
    cn = 0;
  if (cn > 128)
    cn = 128;
  memcpy(natives_buf, methods, (size_t)cn * 24);
  natives = natives_buf;
}
void *NVThreadGetCurrentJNIEnv(void) { return fake_env; }

static void *CallObjectMethod(void *e, void *o, int id, ...) {
  va_list a;
  va_start(a, id);
  void *r = CallObjectMethodV(e, o, id, a);
  va_end(a);
  return r;
}
static int CallBooleanMethod(void *e, void *o, int id, ...) {
  va_list a;
  va_start(a, id);
  int r = CallBooleanMethodV(e, o, id, a);
  va_end(a);
  return r;
}
static int CallIntMethod(void *e, void *o, int id, ...) {
  va_list a;
  va_start(a, id);
  int r = CallIntMethodV(e, o, id, a);
  va_end(a);
  return r;
}
static float CallFloatMethod(void *e, void *o, int id, ...) {
  va_list a;
  va_start(a, id);
  float r = CallFloatMethodV(e, o, id, a);
  va_end(a);
  return r;
}
static void CallVoidMethod(void *e, void *o, int id, ...) {
  va_list a;
  va_start(a, id);
  CallVoidMethodV(e, o, id, a);
  va_end(a);
}

static int GetEnv(void *vm, void **env, int v) {
  *env = fake_env;
  return 0;
}
static int AttachCurrentThread(void *vm, void **env, void *args) {
  *env = fake_env;
  return 0;
}

#define SET(off, fn) *(uintptr_t *)(fake_env + (off)) = (uintptr_t)(fn)
static void build_env(void) {
  for (unsigned i = 0; i < sizeof(fake_env) / sizeof(uintptr_t); i++)
    ((uintptr_t *)fake_env)[i] = (uintptr_t)ret0;

  *(uintptr_t *)(fake_env + 0x00) = (uintptr_t)fake_env;
  SET(0x30, FindClass);
  SET(0x88, ret0);
  SET(0xA8, NewGlobalRef);
  SET(0xB0, ret0);
  SET(0xB8, ret0);
  SET(0x108, GetMethodID);
  SET(0x110, CallObjectMethod);
  SET(0x118, CallObjectMethodV);
  SET(0x128, CallBooleanMethod);
  SET(0x130, CallBooleanMethodV);
  SET(0x188, CallIntMethod);
  SET(0x190, CallIntMethodV);
  SET(0x1B8, CallFloatMethod);
  SET(0x1C0, CallFloatMethodV);
  SET(0x1E8, CallVoidMethod);
  SET(0x1F0, CallVoidMethodV);
  SET(0x538, NewStringUTF);
  SET(0x548, GetStringUTFChars);
  SET(0x550, ret0);
  SET(0x6B8, RegisterNatives);
}

void jni_init_input(void) {
  if (SDL_NumJoysticks() > 0) {
    g_pad = SDL_GameControllerOpen(0);
    fprintf(stderr, "[pad] Opened controller: %s\n",
            g_pad ? "OK" : SDL_GetError());
  }
}

static void (*g_AND_FileUpdated)(double) = NULL;
static void *async_file_worker(void *a) {
  (void)a;
  for (;;) {
    if (g_AND_FileUpdated)
      g_AND_FileUpdated(0.002);
    usleep(1000);
  }
  return NULL;
}
static void start_async_file_worker(void) {
  g_AND_FileUpdated =
      (void (*)(double))so_symbol(&mod_game, "_Z14AND_FileUpdated");
  if (g_AND_FileUpdated) {
    pthread_t t;
    if (pthread_create(&t, NULL, async_file_worker, NULL) == 0)
      pthread_detach(t);
  }
}

typedef struct {
  unsigned (*func)(void *);
  void *arg;
  char *handle;
} OsThreadData;

static void *os_thread_entry(void *p) {
  OsThreadData *td = p;
  unsigned (*func)(void *) = td->func;
  void *arg = td->arg;
  char *h = td->handle;
  free(td);
  if (h)
    h[0x69] = 1;
  int ret = func ? (int)func(arg) : 0;
  if (h)
    h[0x69] = 0;
  return (void *)(intptr_t)ret;
}

static void *my_OS_ThreadLaunch(unsigned (*func)(void *), void *arg,
                                unsigned r2, const char *name, int r4,
                                int prio) {
  (void)r2;
  (void)r4;
  (void)prio;
  char *h = calloc(1, 0x400);
  if (!h)
    return NULL;
  OsThreadData *td = malloc(sizeof(*td));
  td->func = func;
  td->arg = arg;
  td->handle = h;
  pthread_t t;
  if (pthread_create(&t, NULL, os_thread_entry, td) != 0) {
    free(td);
    free(h);
    return NULL;
  }
  h[0x69] = 1;
  memcpy(h + 0x28, &t, sizeof(t));
  return h;
}

static void my_OS_ThreadWait(void *thread) {
  if (!thread)
    return;
  pthread_t t;
  memcpy(&t, (char *)thread + 0x28, sizeof(t));
  pthread_join(t, NULL);
}

static int my_NVThreadSpawnJNIThread(long *out, const void *attr,
                                     const char *name, void *(*entry)(void *),
                                     void *arg) {
  (void)attr;
  (void)name;
  if (!entry)
    return -1;
  pthread_t t;
  int rc = pthread_create(&t, NULL, entry, arg);
  if (rc == 0 && out)
    memcpy(out, &t, sizeof(*out) < sizeof(t) ? sizeof(*out) : sizeof(t));
  return rc;
}

static void hook_safe(const char *name, uintptr_t dst) {
  uintptr_t a = so_find_addr_safe(name);
  if (a)
    hook_arm64(a, dst);
}

static void patch32(uintptr_t off, uint32_t insn) {
  extern void *text_base;
  if (text_base)
    *(uint32_t *)((uintptr_t)text_base + off) = insn;
}

static int gtasa_ScreenGetWidth(void) { return bully_screen_w(); }
static int gtasa_ScreenGetHeight(void) { return bully_screen_h(); }
static void *gtasa_material_passthrough(void *mat, void *data) {
  (void)data;
  return mat;
}
static void *gtasa_OS_ThreadSetValue(void *rq) {
  if (rq)
    *(uint8_t *)((char *)rq + 601) = 0;
  return NULL;
}

static void patch_game_gtasa(void) {
  uintptr_t a;
  if ((a = so_find_addr_safe("UseCloudSaves")))
    *(uint8_t *)a = 0;
  if ((a = so_find_addr_safe("UseTouchSense")))
    *(uint8_t *)a = 0;

  hook_safe("_Z14IsRemovedTracki", (uintptr_t)ret0);
  hook_safe("_Z13SaveTelemetryv", (uintptr_t)ret0);
  hook_safe("_Z13LoadTelemetryv", (uintptr_t)ret0);
  hook_safe("_Z11updateUsageb", (uintptr_t)ret0);
  hook_safe("_Z17AND_BillingUpdateb", (uintptr_t)ret0);
  hook_safe("_Z20AND_SystemInitializev", (uintptr_t)ret0);
  hook_safe("_Z13ProcessEventsb", (uintptr_t)ret0);

  hook_safe("_Z24NVThreadGetCurrentJNIEnvv",
            (uintptr_t)NVThreadGetCurrentJNIEnv);

  hook_safe("_Z17OS_ScreenGetWidthv", (uintptr_t)gtasa_ScreenGetWidth);
  hook_safe("_Z18OS_ScreenGetHeightv", (uintptr_t)gtasa_ScreenGetHeight);

  hook_safe("_Z15OS_ThreadLaunchPFjPvES_jPKci16OSThreadPriority",
            (uintptr_t)my_OS_ThreadLaunch);
  hook_safe("_Z13OS_ThreadWaitPv", (uintptr_t)my_OS_ThreadWait);
  hook_safe("_Z17OS_ThreadSetValuePv", (uintptr_t)gtasa_OS_ThreadSetValue);
  hook_safe("_Z22NVThreadSpawnJNIThreadPlPK14pthread_attr_tPKcPFPvS5_ES5_",
            (uintptr_t)my_NVThreadSpawnJNIThread);

  hook_safe("_ZN17CVehicleModelInfo19SetEnvironmentMapCBEP10RpMaterialPv",
            (uintptr_t)gtasa_material_passthrough);
  hook_safe("_ZN17CVehicleModelInfo16SetEnvMapCoeffCBEP10RpMaterialPv",
            (uintptr_t)gtasa_material_passthrough);
  hook_safe("_ZN17CVehicleModelInfo22SetEnvMapCoeffAtomicCBEP8RpAtomicPv",
            (uintptr_t)gtasa_material_passthrough);

  hook_safe("_Z23OS_LanguageUserSelectedv", (uintptr_t)ret0);
  hook_safe("_Z23OS_LanguageDeviceRegionv", (uintptr_t)ret0);

  patch32(0x70ad9c, 0xd503201f);
  patch32(0x70aa84, 0x2a0003e8);
}

struct JNINativeMethod64 {
  const char *name;
  const char *sig;
  void *fn;
};

void jni_load(void) {
  build_env();
  for (unsigned i = 0; i < sizeof(fake_vm) / sizeof(uintptr_t); i++)
    ((uintptr_t *)fake_vm)[i] = (uintptr_t)ret0;

  *(uintptr_t *)(fake_vm + 0x00) = (uintptr_t)fake_vm;
  *(uintptr_t *)(fake_vm + 0x20) = (uintptr_t)AttachCurrentThread;
  *(uintptr_t *)(fake_vm + 0x30) = (uintptr_t)GetEnv;
  *(uintptr_t *)(fake_vm + 0x38) = (uintptr_t)AttachCurrentThread;

  uintptr_t a = so_find_addr_safe("IsAndroidPaused");
  if (a)
    *(int *)a = 0;

  bully_init_gl();
  if (SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) == 0) {
    jni_init_input();
  }

  SDL_GameControllerEventState(SDL_IGNORE);
  SDL_JoystickEventState(SDL_IGNORE);
  bully_release_current();

  so_make_text_writable();
  patch_game_gtasa();
  so_make_text_executable();
  so_flush_caches();

  int (*JNI_OnLoad)(void *, void *) = (void *)so_find_addr_safe("JNI_OnLoad");
  JNI_OnLoad(fake_vm, NULL);

  struct JNINativeMethod64 *m = (struct JNINativeMethod64 *)natives;
  int (*init)(void *env, void *thiz, int init_graphics) = (void *)m[0].fn;
  void (*setWindowSize)(void *, void *, int, int) = (void *)m[7].fn;
  void (*resumeEvent)(void *, void *) = (void *)m[9].fn;

  init(fake_env, NULL, 1);
  start_async_file_worker();

  // Fire fake android activity cycle events
  usleep(200000);
  if (setWindowSize)
    setWindowSize(fake_env, NULL, bully_screen_w(), bully_screen_h());
  usleep(100000);
  if (resumeEvent)
    resumeEvent(fake_env, NULL);

  /* Keep alive process loop */
  for (;;) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_QUIT)
        _exit(0);
    }
    check_exit_hotkey();
    SDL_Delay(16);
  }
}
