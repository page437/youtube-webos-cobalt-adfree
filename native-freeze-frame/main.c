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
#include <GLES3/gl3.h>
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

// V4L2_CID_EXT_CAPTURE_PLANE_INFO and _PLANE_PROP.
#define CAPTURE_PLANE_INFO (V4L2_CID_USER_BASE + 0x2100 + 1)
#define CAPTURE_PLANE_PROP (V4L2_CID_USER_BASE + 0x2100 + 3)
typedef struct { uint32_t stride; VtRegion plane, active; } CapturePlaneInfo;
typedef struct { int32_t location; VtRegion plane; int32_t buffers; } CapturePlaneProp;
#define CAPTURE_SCALER_OUTPUT 1   // before color temperature, eye comfort etc.
#define CAPTURE_DISPLAY_OUTPUT 2  // after them

static int before_processing;
static VtRegion video;       // Where the video is on the TV's plane; w is 0 if unknown.
static VtRegion full_plane;  // The plane size libvt asked for.

// Replaces libc's ioctl for libvt (the executable is linked with -rdynamic).
// libvt always asks the driver for DISPLAY_OUTPUT, whatever
// VT_SetTextureSourceLocation was given; ask for SCALER_OUTPUT instead. There
// the picture has only the video's own size, and the driver must be told so,
// or the rows come out garbled for 4:3, vertical etc. libvt gives up on a size
// it did not ask for, so it keeps seeing the one it did. If the video's size is
// unknown or this TV refuses, the original request goes through.
int ioctl(int fd, unsigned long request, ...) {
  va_list args;
  va_start(args, request);
  void* argument = va_arg(args, void*);
  va_end(args);
  struct v4l2_ext_control* control = NULL;
  if ((request == VIDIOC_S_EXT_CTRLS || request == VIDIOC_G_EXT_CTRLS) && argument) {
    struct v4l2_ext_controls* controls = argument;
    if (controls->count == 1 && controls->controls[0].string) control = controls->controls;
  }
  if (control && request == VIDIOC_S_EXT_CTRLS && control->id == CAPTURE_PLANE_PROP &&
      control->size >= sizeof(CapturePlaneProp) && video.w) {
    CapturePlaneProp* prop = (CapturePlaneProp*)control->string;
    if (prop->location == CAPTURE_DISPLAY_OUTPUT) {
      const CapturePlaneProp original = *prop;
      prop->location = CAPTURE_SCALER_OUTPUT;
      prop->plane = (VtRegion){0, 0, video.w, video.h};
      const int result = syscall(SYS_ioctl, fd, request, argument);
      *prop = original;
      before_processing = result == 0;
      full_plane = original.plane;
      if (result == 0) return 0;
    }
  }
  const int result = syscall(SYS_ioctl, fd, request, argument);
  if (result == 0 && control && request == VIDIOC_G_EXT_CTRLS && control->id == CAPTURE_PLANE_INFO &&
      control->size >= sizeof(CapturePlaneInfo) && before_processing) {
    CapturePlaneInfo* info = (CapturePlaneInfo*)control->string;
    info->plane = info->active = full_plane;
  }
  return result;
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
  static const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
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

static FILE* AskVideoArea(void) {
  return popen("luna-send -n 1 luna://com.webos.service.videooutput/getStatus '{}' 2>/dev/null", "r");
}

static VtRegion ReadVideoArea(FILE* status) {
  VtRegion area = {0, 0, 0, 0};
  char text[4096];
  const size_t length = status ? fread(text, 1, sizeof text - 1, status) : 0;
  text[length] = 0;
  if (status) pclose(status);
  unsigned w, h, x, y;
  const char* output = strstr(text, "\"displayOutput\":");  // The first entry is the main video.
  if (output && sscanf(output, "\"displayOutput\":{\"width\":%u,\"height\":%u,\"x\":%u,\"y\":%u}", &w, &h, &x, &y) == 4 &&
      w >= 16 && h >= 16 && w <= 3840 && h <= 2160 && x <= 3840 - w && y <= 2160 - h) {
    area.x = x; area.y = y; area.w = w; area.h = h;
  }
  return area;
}

static GLuint Shader(GLenum type, const char* source) {
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, NULL);
  glCompileShader(shader);
  return shader;
}

static const char kPlainVertex[] =
    "attribute vec2 p; varying highp vec2 t;"
    "void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }";
static const char kPlainFragment[] =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision mediump float; varying highp vec2 t; uniform samplerExternalOES s;"
    "void main() { gl_FragColor = vec4(texture2D(s, t).rgb, 1.0); }";

// The driver writes the rows of a video that does not fill the screen (4:3,
// vertical, ...) one directly after the other, each padded to a multiple of
// ROW_ALIGNMENT, while the texture has rows of the full plane width. Find each pixel by its position in memory, and put the
// picture where it is on screen, black around it.
#define ROW_ALIGNMENT 16
static const char kPackedVertex[] =
    "#version 300 es\n"
    "in vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }";
static const char kPackedFragment[] =
    "#version 300 es\n"
    "#extension GL_EXT_YUV_target : require\n"
    "#extension GL_OES_EGL_image_external_essl3 : enable\n"
    "precision highp float; precision highp int;"
    "uniform highp __samplerExternal2DY2YEXT s;"
    "uniform ivec4 area; uniform ivec2 plane; uniform int pitch; uniform vec2 scale; out vec4 color;"
    "float Luma(ivec2 v) {"
    "  v = clamp(v, ivec2(0), area.zw - 1); int i = v.y * pitch + v.x;"
    "  return texelFetch(s, ivec2(i % plane.x, i / plane.x), 0).r; }"
    "vec2 Chroma(ivec2 v) {"
    "  int i = v.y / 2 * (pitch / 2) + v.x / 2, half_row = plane.x / 2;"
    "  return texelFetch(s, ivec2(i % half_row, i / half_row) * 2, 0).gb; }"
    "void main() {"
    "  ivec2 v = ivec2(floor(gl_FragCoord.xy) * scale) - area.xy;"
    "  if (any(lessThan(v, ivec2(0))) || any(greaterThanEqual(v, area.zw))) { color = vec4(0, 0, 0, 1); return; }"
    "  float y = (Luma(v) + Luma(v + ivec2(1, 0)) + Luma(v + ivec2(0, 1)) + Luma(v + ivec2(1, 1))) * 0.25;"
    "  color = vec4(yuv_2_rgb(vec3(y, Chroma(v)), itu_709), 1.0); }";

// Copies the external video texture into ordinary RGBA pixels, top row first.
static int ReadTexture(uint32_t texture, VtRegion plane, VtRegion area, int w, int h, uint8_t* pixels) {
  const int packed = before_processing && (area.w != plane.w || area.h != plane.h);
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
  glAttachShader(program, Shader(GL_VERTEX_SHADER, packed ? kPackedVertex : kPlainVertex));
  glAttachShader(program, Shader(GL_FRAGMENT_SHADER, packed ? kPackedFragment : kPlainFragment));
  glBindAttribLocation(program, 0, "p");
  glLinkProgram(program);
  GLint linked = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  if (!linked) return 0;
  glUseProgram(program);
  if (packed) {
    glUniform4i(glGetUniformLocation(program, "area"), area.x, area.y, area.w, area.h);
    glUniform2i(glGetUniformLocation(program, "plane"), plane.w, plane.h);
    glUniform1i(glGetUniformLocation(program, "pitch"), (area.w + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT * ROW_ALIGNMENT);
    glUniform2f(glGetUniformLocation(program, "scale"), (float)plane.w / w, (float)plane.h / h);
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(TEXTURE_EXTERNAL_OES, texture);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, packed ? GL_NEAREST : GL_LINEAR);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, packed ? GL_NEAREST : GL_LINEAR);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
  glEnableVertexAttribArray(0);
  glViewport(0, 0, w, h);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  return glGetError() == GL_NO_ERROR;
}

// A wrong row length slants the picture: each row then matches the next one far
// better when shifted by some fixed number of pixels. Real pictures do not do
// that over their whole height, so report failure and let the app fall back.
static int LooksSlanted(const uint8_t* pixels, int w, int h, VtRegion plane, VtRegion area) {
  enum { REACH = 20 };
  const int left = area.x * w / plane.w + REACH + 2, right = (area.x + area.w) * w / plane.w - REACH - 2;
  const int top = area.y * h / plane.h + 2, bottom = (area.y + area.h) * h / plane.h - 3;
  uint32_t sums[2 * REACH + 1] = {0}, count = 0;
  for (int y = top; y < bottom; y += 9) {
    const uint8_t *row = pixels + (size_t)y * w * 4 + 1, *next = row + (size_t)w * 4;
    for (int x = left; x < right; x += 5, count++) {
      for (int shift = -REACH; shift <= REACH; shift++) sums[shift + REACH] += abs(row[x * 4] - next[(x + shift) * 4]);
    }
  }
  uint32_t best = sums[REACH];
  for (int i = 0; i <= 2 * REACH; i++) if (sums[i] < best) best = sums[i];
  return sums[REACH] > count && best < sums[REACH] / 10 * 7;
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

  FILE* status = AskVideoArea();  // Runs alongside the setup below.
  EGLDisplay display;
  if (!LoadVt()) return Fail("libvt");
  if (!InitGl(&display)) return Fail("egl");
  const int w = resolution.w, h = resolution.h;
  uint8_t* pixels = malloc((size_t)w * h * 4);
  if (!pixels) return Fail("memory");

  video = ReadVideoArea(status);
  if (!video.w) video = ReadVideoArea(AskVideoArea());  // The answer is sometimes empty.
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
      if (!error && !ReadTexture(texture, info.max, video, w, h, pixels)) error = "gl";
      if (!error && before_processing && LooksSlanted(pixels, w, h, info.max, video)) error = "picture slanted";
      read_at = NowMs();
      vt.UnRegisterEventHandler(context);
    }
    if (texture) vt.DeleteTexture(context, texture);
    vt.DeleteContext(context);
  }
  vt.ReleaseVideoWindowResource(resource);
  if (!error && !WriteJpeg(argv[1], pixels, w, h)) error = "write";
  if (error) return Fail(error);
  printf("ok %dx%d %s, video %ux%u, frame %.0f ms, read %.0f ms, total %.0f ms\n", w, h,
         before_processing ? "unprocessed" : "processed", video.w, video.h, frame_at - start, read_at - frame_at, NowMs() - start);
  fflush(stdout);
  _exit(0);  // The process ends here; skip the slow EGL teardown.
}
