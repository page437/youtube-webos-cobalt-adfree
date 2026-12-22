// Freeze frame: covers the player with a still of the current video frame,
// full screen, while the sound keeps playing.
//
// Cobalt has no 2D canvas and cannot read the hardware video plane, so the
// frame comes from the native side: h5vcc.system.ytafCaptureFrame() asks the
// TV capture service for the picture and returns it as a JPEG data URL.
// Builds without that hook fall back to the video's thumbnail.
//
// Thumbnail fallback: two stacked layers, hqdefault (exists for every video,
// letterboxed 4:3, hence `cover`) under maxresdefault (sharp 16:9, missing
// for some videos; a failed load leaves the layer empty and the lower one
// shows).

const OVERLAY_ID = 'ytaf-freeze-frame';
const VIDEO_ID_RE = /[?&]v=([A-Za-z0-9_-]{11})/;
const REFRESH_MS = 2000;
// After autoplay switches songs, wait until the new video is on screen.
const RECAPTURE_DELAY_MS = 4000;

let refreshTimer = null;
let recaptureTimer = null;
let shownVideoId = null;

/** The id of the video being watched, from the TV app's hash route, or null. */
export function currentVideoId(href = window.location.href) {
  const match = VIDEO_ID_RE.exec(String(href || ''));
  return match ? match[1] : null;
}

/**
 * The current video frame as a data URL from the native capture hook, or
 * null when this build has none or the capture failed.
 */
export function captureFrame(system = globalThis.h5vcc && globalThis.h5vcc.system) {
  if (!system || typeof system.ytafCaptureFrame !== 'function') return null;
  try {
    const url = system.ytafCaptureFrame();
    return typeof url === 'string' && url.indexOf('data:image/') === 0 ? url : null;
  } catch (e) {
    return null;
  }
}

function layer(size) {
  const el = document.createElement('div');
  el.style.position = 'absolute';
  el.style.top = '0';
  el.style.left = '0';
  el.style.width = '100%';
  el.style.height = '100%';
  el.style.backgroundRepeat = 'no-repeat';
  el.style.backgroundPosition = 'center';
  el.style.backgroundSize = size;
  return el;
}

function showFrame(overlay, url) {
  overlay.childNodes[0].style.backgroundImage = 'none';
  overlay.childNodes[1].style.backgroundImage = 'url("' + url + '")';
}

function showThumbnail(overlay, videoId) {
  const base = 'https://i.ytimg.com/vi/' + videoId + '/';
  overlay.childNodes[0].style.backgroundImage = 'url("' + base + 'hqdefault.jpg")';
  overlay.childNodes[1].style.backgroundImage = 'url("' + base + 'maxresdefault.jpg")';
}

/** Whether the freeze frame is showing. */
export function isFreezeActive() {
  return Boolean(document.getElementById(OVERLAY_ID));
}

/** Removes the freeze frame, if any. */
export function endFreeze() {
  const overlay = document.getElementById(OVERLAY_ID);
  if (overlay && overlay.parentNode) overlay.parentNode.removeChild(overlay);
  if (refreshTimer) clearInterval(refreshTimer);
  if (recaptureTimer) clearTimeout(recaptureTimer);
  refreshTimer = null;
  recaptureTimer = null;
  shownVideoId = null;
}

/**
 * Shows the freeze frame, or ends it if it is showing. Returns false when no
 * video is open, so the caller can tell the user.
 */
export function toggleFreezeFrame() {
  if (isFreezeActive()) {
    endFreeze();
    return true;
  }
  const videoId = currentVideoId();
  if (!videoId || !document.querySelector('video')) return false;

  // Capture before the overlay exists, so a whole-panel capture shows the
  // video and not our own cover.
  const frame = captureFrame();

  const overlay = document.createElement('div');
  overlay.id = OVERLAY_ID;
  overlay.style.position = 'fixed';
  overlay.style.top = '0';
  overlay.style.left = '0';
  overlay.style.width = '100%';
  overlay.style.height = '100%';
  overlay.style.backgroundColor = '#000';
  // Above YouTube's player and controls, below the YTAF menu and toasts.
  overlay.style.zIndex = '9990';
  overlay.appendChild(layer('cover'));
  overlay.appendChild(layer('contain'));
  document.body.appendChild(overlay);
  shownVideoId = videoId;
  if (frame) showFrame(overlay, frame);
  else showThumbnail(overlay, videoId);

  // Follow autoplay / playlists: the next song gets its own picture.
  refreshTimer = setInterval(() => {
    const current = document.getElementById(OVERLAY_ID);
    if (!current) return endFreeze();
    const id = currentVideoId();
    if (!id || id === shownVideoId) return;
    shownVideoId = id;
    if (!frame) {
      showThumbnail(current, id);
      return;
    }
    if (recaptureTimer) clearTimeout(recaptureTimer);
    recaptureTimer = setTimeout(() => {
      recaptureTimer = null;
      const still = document.getElementById(OVERLAY_ID);
      if (!still) return;
      const next = captureFrame();
      if (next) showFrame(still, next);
      else showThumbnail(still, id);
    }, RECAPTURE_DELAY_MS);
  }, REFRESH_MS);
  return true;
}
