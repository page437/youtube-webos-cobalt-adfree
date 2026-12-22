#ifndef STARBOARD_WEBOS_ARM_YTAF_FRAME_CAPTURE_H_
#define STARBOARD_WEBOS_ARM_YTAF_FRAME_CAPTURE_H_

#include <string>

namespace starboard {
namespace shared {
namespace webos {

// Freeze frame: grabs the current video frame (the video plane alone when
// the TV allows it, else the whole panel) through the TV capture service
// (com.webos.service.capture/executeOneShot) and returns it as
// "data:image/jpeg;base64,...". The page cannot read the
// hardware video plane itself, so this is the only way to get the frame.
// Blocks the caller for at most a few seconds; returns "" on any failure.
std::string CaptureWebOsDisplayAsDataUrl();

// Exposed for tests.
std::string EncodeBase64(const std::string& bytes);

}  // namespace webos
}  // namespace shared
}  // namespace starboard

#endif  // STARBOARD_WEBOS_ARM_YTAF_FRAME_CAPTURE_H_
