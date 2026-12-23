#include "starboard/webos/arm/ytaf_frame_capture.h"

#include <json-c/json.h>
#include <luna-service2/lunaservice.h>
#include <unistd.h>

#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>

#include "starboard/webos/arm/lg_native_bus.h"

namespace starboard {
namespace shared {
namespace webos {
namespace {

// Preferred way: the ytaf-freeze-frame helper next to this binary takes the
// untouched frame from the video pipeline (native-freeze-frame/main.c). It
// needs a device the app jail lacks, so the Homebrew Channel runs it.
constexpr char kExecUri[] = "luna://org.webosbrew.hbchannel.service/exec";
constexpr char kHelperName[] = "ytaf-freeze-frame";
// Fallback: the TV's screen capture. It includes the TV's picture processing,
// so the still looks tinted when e.g. eye comfort mode is on.
constexpr char kCaptureUri[] =
    "luna://com.webos.service.capture/executeOneShot";
// Written by the capture service (root), read back here, then removed.
constexpr char kCapturePath[] = "/tmp/ytaf-freeze-frame.jpg";
// VIDEO grabs only the video plane: no player controls, toasts or our own
// overlay in the picture. Some states refuse it, then DISPLAY (whole panel).
// 720p: the video runs on during the capture, and 1080p takes about twice as
// long (0.43 s vs 0.20 s on webOS 6), so the still would jump back further.
constexpr const char* kCaptureParams[] = {
    "{\"path\":\"/tmp/ytaf-freeze-frame.jpg\",\"method\":\"VIDEO\","
    "\"format\":\"JPEG\",\"width\":1280,\"height\":720}",
    "{\"path\":\"/tmp/ytaf-freeze-frame.jpg\",\"method\":\"DISPLAY\","
    "\"format\":\"JPEG\",\"width\":1280,\"height\":720}",
};
constexpr auto kCaptureTimeout = std::chrono::seconds(4);

// Shared between the waiting caller and the Luna reply, which runs on the
// libhelpers dispatch thread. The reply owns one reference, so a reply that
// arrives after a timeout still has valid state to write to.
struct CaptureState {
  std::mutex mutex;
  std::condition_variable done_cv;
  bool done = false;
  bool ok = false;
};

bool ReplySucceeded(const char* payload) {
  json_object* object = payload ? json_tokener_parse(payload) : nullptr;
  bool ok = false;
  json_object* result = nullptr;
  if (object && json_object_object_get_ex(object, "returnValue", &result) &&
      json_object_is_type(result, json_type_boolean)) {
    ok = json_object_get_boolean(result) != 0;
  }
  if (object) json_object_put(object);
  return ok;
}

bool CaptureReply(LSHandle*, LSMessage* message, void* user_data) {
  auto* holder = static_cast<std::shared_ptr<CaptureState>*>(user_data);
  const char* payload = LSMessageGetPayload(message);
  // stderr, not SB_LOG: gold builds compile non-fatal logging out.
  std::fprintf(stderr, "[freeze-frame] reply: %.300s\n",
               payload ? payload : "(empty)");
  {
    std::lock_guard<std::mutex> lock((*holder)->mutex);
    (*holder)->ok = ReplySucceeded(payload);
    (*holder)->done = true;
  }
  (*holder)->done_cv.notify_all();
  delete holder;
  return true;
}

}  // namespace

std::string EncodeBase64(const std::string& bytes) {
  static const char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((bytes.size() + 2) / 3 * 4);
  size_t i = 0;
  for (; i + 2 < bytes.size(); i += 3) {
    const uint32_t n = (static_cast<uint8_t>(bytes[i]) << 16) |
                       (static_cast<uint8_t>(bytes[i + 1]) << 8) |
                       static_cast<uint8_t>(bytes[i + 2]);
    out.push_back(kAlphabet[(n >> 18) & 63]);
    out.push_back(kAlphabet[(n >> 12) & 63]);
    out.push_back(kAlphabet[(n >> 6) & 63]);
    out.push_back(kAlphabet[n & 63]);
  }
  if (i < bytes.size()) {
    uint32_t n = static_cast<uint8_t>(bytes[i]) << 16;
    const bool two = i + 1 < bytes.size();
    if (two) n |= static_cast<uint8_t>(bytes[i + 1]) << 8;
    out.push_back(kAlphabet[(n >> 18) & 63]);
    out.push_back(kAlphabet[(n >> 12) & 63]);
    out.push_back(two ? kAlphabet[(n >> 6) & 63] : '=');
    out.push_back('=');
  }
  return out;
}

namespace {

// Shell command for the helper, or "" when it is not packaged. The jail shows
// the app directory under its real path, so the path is valid outside as well.
std::string HelperCommand() {
  char exe[PATH_MAX];
  const ssize_t length = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (length <= 0) return std::string();
  std::string path(exe, static_cast<size_t>(length));
  path.replace(path.rfind('/') + 1, std::string::npos, kHelperName);
  // The path goes into a root shell and into JSON: plain characters only.
  if (path.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                             "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/._-") !=
          std::string::npos ||
      access(path.c_str(), X_OK) != 0) {
    return std::string();
  }
  return path + " " + kCapturePath;
}

// One Luna call that writes kCapturePath; true once it reports success.
bool RunCapture(LSHandle* bus, const char* uri, const char* params) {
  unlink(kCapturePath);

  auto state = std::make_shared<CaptureState>();
  auto* holder = new std::shared_ptr<CaptureState>(state);
  LSError error;
  LSErrorInit(&error);
  LSMessageToken token = LSMESSAGE_TOKEN_INVALID;
  if (!LSCallOneReply(bus, uri, params, CaptureReply, holder,
                      &token, &error)) {
    std::fprintf(stderr, "[freeze-frame] call failed: %s\n",
                 error.message ? error.message : "unknown error");
    LSErrorFree(&error);
    delete holder;
    return false;
  }
  LSErrorFree(&error);

  std::unique_lock<std::mutex> lock(state->mutex);
  if (!state->done_cv.wait_for(lock, kCaptureTimeout,
                               [&] { return state->done; })) {
    std::fprintf(stderr, "[freeze-frame] timed out: %s\n", uri);
    return false;
  }
  return state->ok;
}

}  // namespace

std::string CaptureWebOsDisplayAsDataUrl() {
  LSHandle* bus = LgNativeAppBus();
  if (!bus) {
    std::fprintf(stderr, "[freeze-frame] no app Luna bus available\n");
    return std::string();
  }
  bool ok = false;
  const std::string command = HelperCommand();
  if (!command.empty()) {
    const std::string params = "{\"command\":\"" + command + "\"}";
    ok = RunCapture(bus, kExecUri, params.c_str());
  }
  std::fprintf(stderr, "[freeze-frame] source: %s\n",
               ok ? "video pipeline" : "screen capture");
  for (const char* params : kCaptureParams) {
    if (ok) break;
    ok = RunCapture(bus, kCaptureUri, params);
  }
  if (!ok) return std::string();

  std::ifstream file(kCapturePath, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(file)),
                    std::istreambuf_iterator<char>());
  file.close();
  unlink(kCapturePath);
  if (bytes.empty()) {
    std::fprintf(stderr, "[freeze-frame] file empty or unreadable\n");
    return std::string();
  }
  return "data:image/jpeg;base64," + EncodeBase64(bytes);
}

}  // namespace webos
}  // namespace shared
}  // namespace starboard
