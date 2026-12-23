// ytaf-freeze-frame: saves the video frame that is on screen right now as a
// JPEG. It takes the frame from the video pipeline through libvt, the way LG's
// own web browser does, in full resolution and before the TV's picture
// processing (see ioctl() below). A screen capture is taken after it, and the
// TV would then tint the still a second time.
//
// Runs as root through the Homebrew Channel exec service: libvt needs
// /dev/video60, which app jails do not contain.
//
// Usage: ytaf-freeze-frame <output.jpg> [width height]
// Prints one line of timings; exit code 0 means the file is complete.
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <linux/videodev2.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <jpeglib.h>

#define TEXTURE_EXTERNAL_OES 0x8D65
#define FRAME_TIMEOUT_MS 1000

typedef struct { uint16_t w, h; } VtResolution;
typedef struct { uint16_t x, y, w, h; } VtRegion;
// The spare bytes absorb fields that newer firmware may append.
typedef struct { uint8_t head[4]; VtRegion active, max; uint8_t spare[128]; } VtOutputInfo;
typedef void (*VtHandler)(int type, void* data, void* user);

static struct {
  int (*CreateVideoWindow)(int path);
  int (*AcquireVideoWindowResource)(int window, uint32_t* resource);
  int (*ReleaseVideoWindowResource)(uint32_t resource);
  int (*CreateContext)(uint32_t resource, int buffers);
  int (*DeleteContext)(int context);
  int (*SetTextureSourceRegion)(int context, int region);
  int (*SetTextureSourceLocation)(int context, int location);
  int (*SetTextureResolution)(int context, VtResolution* resolution);
  int (*RegisterEventHandler)(int context, VtHandler handler, void* user);
  int (*UnRegisterEventHandler)(int context);
  int (*GetAvailableTexture)(uint32_t resource, int context, uint32_t* texture, VtOutputInfo* info);
  int (*DeleteTexture)(int context, uint32_t texture);
} vt;

// V4L2_CID_EXT_CAPTURE_PLANE_PROP; its first field is the capture location.
#define CAPTURE_PLANE_PROP (V4L2_CID_USER_BASE + 0x2100 + 3)
#define CAPTURE_SCALER_OUTPUT 1   // before color temperature, eye comfort etc.
#define CAPTURE_DISPLAY_OUTPUT 2  // after them

static int before_processing;

// Replaces libc's ioctl for libvt (the executable is linked with -rdynamic).
// libvt always asks the driver for DISPLAY_OUTPUT, whatever
// VT_SetTextureSourceLocation was given; ask for SCALER_OUTPUT instead, and
// repeat the original request if this TV refuses that.
int ioctl(int fd, unsigned long request, ...) {
  va_list args;
  va_start(args, request);
  void* argument = va_arg(args, void*);
  va_end(args);
  if (request == VIDIOC_S_EXT_CTRLS && argument) {
    struct v4l2_ext_controls* controls = argument;
    if (controls->count == 1 && controls->controls[0].id == CAPTURE_PLANE_PROP &&
        controls->controls[0].size >= 4 && controls->controls[0].string) {
      int32_t* location = (int32_t*)controls->controls[0].string;
      if (*location == CAPTURE_DISPLAY_OUTPUT) {
        *location = CAPTURE_SCALER_OUTPUT;
        const int result = syscall(SYS_ioctl, fd, request, argument);
        *location = CAPTURE_DISPLAY_OUTPUT;
        before_processing = result == 0;
        if (result == 0) return 0;
      }
    }
  }
  return syscall(SYS_ioctl, fd, request, argument);
}

static pthread_mutex_t frame_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t frame_cond = PTHREAD_COND_INITIALIZER;
static int frame_ready;

static void OnVtEvent(int type, void* data, void* user) {
  (void)data; (void)user;
  if (type != 0) return;  // VT_AVAILABLE
  pthread_mutex_lock(&frame_mutex);
  frame_ready = 1;
  pthread_cond_signal(&frame_cond);
  pthread_mutex_unlock(&frame_mutex);
}

static int WaitForFrame(void) {
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += FRAME_TIMEOUT_MS / 1000;
  pthread_mutex_lock(&frame_mutex);
  int rc = 0;
  while (!frame_ready && rc == 0) rc = pthread_cond_timedwait(&frame_cond, &frame_mutex, &until);
  const int ready = frame_ready;
  frame_ready = 0;
  pthread_mutex_unlock(&frame_mutex);
  return ready;
}

static double NowMs(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int Fail(const char* what) { printf("failed: %s\n", what); return 1; }

static int LoadVt(void) {
  void* lib = dlopen("libvt.so.1", RTLD_NOW);
  if (!lib) return 0;
#define LOAD(name) if (!(*(void**)&vt.name = dlsym(lib, "VT_" #name))) return 0
  LOAD(CreateVideoWindow); LOAD(AcquireVideoWindowResource); LOAD(ReleaseVideoWindowResource);
  LOAD(CreateContext); LOAD(DeleteContext); LOAD(SetTextureSourceRegion);
  LOAD(SetTextureSourceLocation); LOAD(SetTextureResolution); LOAD(RegisterEventHandler);
  LOAD(UnRegisterEventHandler); LOAD(GetAvailableTexture); LOAD(DeleteTexture);
#undef LOAD
  return 1;
}

static int InitGl(EGLDisplay* display) {
  static const EGLint config_attribs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  static const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  static const EGLint surface_attribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  EGLConfig config;
  EGLint count = 0;
  *display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(*display, NULL, NULL)) return 0;
  if (!eglChooseConfig(*display, config_attribs, &config, 1, &count) || !count) return 0;
  eglBindAPI(EGL_OPENGL_ES_API);
  EGLContext context = eglCreateContext(*display, config, EGL_NO_CONTEXT, context_attribs);
  EGLSurface surface = eglCreatePbufferSurface(*display, config, surface_attribs);
  return eglMakeCurrent(*display, surface, surface, context);
}

static GLuint Shader(GLenum type, const char* source) {
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, NULL);
  glCompileShader(shader);
  return shader;
}

// Copies the external video texture into ordinary RGBA pixels, top row first.
static int ReadTexture(uint32_t texture, int w, int h, uint8_t* pixels) {
  static const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
  GLuint target, framebuffer;
  glGenTextures(1, &target);
  glBindTexture(GL_TEXTURE_2D, target);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
  GLuint program = glCreateProgram();
  glAttachShader(program, Shader(GL_VERTEX_SHADER,
      "attribute vec2 p; varying highp vec2 t;"
      "void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }"));
  glAttachShader(program, Shader(GL_FRAGMENT_SHADER,
      "#extension GL_OES_EGL_image_external : require\n"
      "precision mediump float; varying highp vec2 t; uniform samplerExternalOES s;"
      "void main() { gl_FragColor = vec4(texture2D(s, t).rgb, 1.0); }"));
  glBindAttribLocation(program, 0, "p");
  glLinkProgram(program);
  GLint linked = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  if (!linked) return 0;
  glUseProgram(program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(TEXTURE_EXTERNAL_OES, texture);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
  glEnableVertexAttribArray(0);
  glViewport(0, 0, w, h);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  return glGetError() == GL_NO_ERROR;
}

// Writes next to the target and renames, so a reader never sees half a file.
static int WriteJpeg(const char* path, const uint8_t* pixels, int w, int h) {
  char temporary[512];
  if (snprintf(temporary, sizeof temporary, "%s.part", path) >= (int)sizeof temporary) return 0;
  unlink(temporary);
  FILE* file = fopen(temporary, "wbx");
  if (!file) return 0;
  struct jpeg_compress_struct jpeg;
  struct jpeg_error_mgr error;  // The default handler exits on error: exit code 1.
  jpeg.err = jpeg_std_error(&error);
  jpeg_create_compress(&jpeg);
  jpeg_stdio_dest(&jpeg, file);
  jpeg.image_width = w;
  jpeg.image_height = h;
  jpeg.input_components = 4;
  jpeg.in_color_space = JCS_EXT_RGBX;
  jpeg_set_defaults(&jpeg);
  jpeg_set_quality(&jpeg, 90, TRUE);
  jpeg.dct_method = JDCT_IFAST;
  jpeg_start_compress(&jpeg, TRUE);
  while (jpeg.next_scanline < jpeg.image_height) {
    JSAMPROW row = (JSAMPROW)(pixels + (size_t)jpeg.next_scanline * w * 4);
    jpeg_write_scanlines(&jpeg, &row, 1);
  }
  jpeg_finish_compress(&jpeg);
  jpeg_destroy_compress(&jpeg);
  fchmod(fileno(file), 0644);
  return fclose(file) == 0 && rename(temporary, path) == 0;
}

int main(int argc, char** argv) {
  if (argc != 2 && argc != 4) return Fail("usage: <output.jpg> [width height]");
  VtResolution resolution = {1920, 1080};
  if (argc == 4) { resolution.w = atoi(argv[2]); resolution.h = atoi(argv[3]); }
  if (resolution.w < 16 || resolution.h < 16 || resolution.w > 3840 || resolution.h > 2160) return Fail("size");
  alarm(5);  // Never hang around holding the video resource.
  const double start = NowMs();

  EGLDisplay display;
  if (!LoadVt()) return Fail("libvt");
  if (!InitGl(&display)) return Fail("egl");
  const int w = resolution.w, h = resolution.h;
  uint8_t* pixels = malloc((size_t)w * h * 4);
  if (!pixels) return Fail("memory");

  uint32_t resource = 0;
  const int window = vt.CreateVideoWindow(0);
  if (window == -1 || vt.AcquireVideoWindowResource(window, &resource) != 0) return Fail("video window");
  const char* error = NULL;
  double frame_at = 0, read_at = 0;
  const int context = vt.CreateContext(resource, 2);
  if (context == 0 || context == -1) {
    error = "vt context";
  } else {
    uint32_t texture = 0;
    VtOutputInfo info;
    memset(&info, 0, sizeof info);
    if (vt.SetTextureSourceRegion(context, 1 /* MAX */) != 0 ||
        vt.SetTextureSourceLocation(context, 1 /* DISPLAY, as in LG's browser */) != 0 ||
        vt.SetTextureResolution(context, &resolution) != 0 ||
        vt.RegisterEventHandler(context, OnVtEvent, NULL) != 0) {
      error = "vt setup";
    } else {
      if (!WaitForFrame()) error = "no video frame";
      else if (vt.GetAvailableTexture(resource, context, &texture, &info) != 0 || !texture) error = "vt texture";
      frame_at = NowMs();
      if (!error && !ReadTexture(texture, w, h, pixels)) error = "gl";
      read_at = NowMs();
      vt.UnRegisterEventHandler(context);
    }
    if (texture) vt.DeleteTexture(context, texture);
    vt.DeleteContext(context);
  }
  vt.ReleaseVideoWindowResource(resource);
  if (!error && !WriteJpeg(argv[1], pixels, w, h)) error = "write";
  if (error) return Fail(error);
  printf("ok %dx%d %s, frame %.0f ms, read %.0f ms, total %.0f ms\n", w, h,
         before_processing ? "unprocessed" : "processed", frame_at - start, read_at - frame_at, NowMs() - start);
  fflush(stdout);
  _exit(0);  // The process ends here; skip the slow EGL teardown.
}
