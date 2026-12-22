#include "starboard/webos/arm/ytaf_frame_capture.h"

#include <json-c/json.h>
#include <luna-service2/lunaservice.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>

#include "starboard/common/log.h"
#include "starboard/webos/arm/lg_native_bus.h"

namespace starboard {
namespace shared {
namespace webos {
namespace {

constexpr char kCaptureUri[] =
    "luna://com.webos.service.capture/executeOneShot";
// Written by the capture service (root), read back here, then removed.
constexpr char kCapturePath[] = "/tmp/ytaf-freeze-frame.jpg";
// VIDEO grabs only the video plane: no player controls, toasts or our own
// overlay in the picture. Some states refuse it, then DISPLAY (whole panel).
constexpr const char* kCaptureParams[] = {
    "{\"path\":\"/tmp/ytaf-freeze-frame.jpg\",\"method\":\"VIDEO\","
    "\"format\":\"JPEG\",\"width\":1920,\"height\":1080}",
    "{\"path\":\"/tmp/ytaf-freeze-frame.jpg\",\"method\":\"DISPLAY\","
    "\"format\":\"JPEG\",\"width\":1920,\"height\":1080}",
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
  SB_LOG(INFO) << "[freeze-frame] capture reply: "
               << (payload ? payload : "(empty)");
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

// One executeOneShot call; true once the service reports success.
bool RunCapture(LSHandle* bus, const char* params) {
  unlink(kCapturePath);

  auto state = std::make_shared<CaptureState>();
  auto* holder = new std::shared_ptr<CaptureState>(state);
  LSError error;
  LSErrorInit(&error);
  LSMessageToken token = LSMESSAGE_TOKEN_INVALID;
  if (!LSCallOneReply(bus, kCaptureUri, params, CaptureReply, holder,
                      &token, &error)) {
    SB_LOG(WARNING) << "[freeze-frame] capture call failed: "
                    << (error.message ? error.message : "unknown error");
    LSErrorFree(&error);
    delete holder;
    return false;
  }
  LSErrorFree(&error);

  std::unique_lock<std::mutex> lock(state->mutex);
  if (!state->done_cv.wait_for(lock, kCaptureTimeout,
                               [&] { return state->done; })) {
    SB_LOG(WARNING) << "[freeze-frame] capture timed out";
    return false;
  }
  return state->ok;
}

}  // namespace

std::string CaptureWebOsDisplayAsDataUrl() {
  LSHandle* bus = LgNativeAppBus();
  if (!bus) {
    SB_LOG(WARNING) << "[freeze-frame] no app Luna bus available";
    return std::string();
  }
  bool ok = false;
  for (const char* params : kCaptureParams) {
    if ((ok = RunCapture(bus, params))) break;
  }
  if (!ok) return std::string();

  std::ifstream file(kCapturePath, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(file)),
                    std::istreambuf_iterator<char>());
  file.close();
  unlink(kCapturePath);
  if (bytes.empty()) {
    SB_LOG(WARNING) << "[freeze-frame] capture file empty or unreadable";
    return std::string();
  }
  SB_LOG(INFO) << "[freeze-frame] captured " << bytes.size() << " bytes";
  return "data:image/jpeg;base64," + EncodeBase64(bytes);
}

}  // namespace webos
}  // namespace shared
}  // namespace starboard
