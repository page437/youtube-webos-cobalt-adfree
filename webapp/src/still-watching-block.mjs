export const HIDE_STILL_WATCHING_CONFIG_KEY = 'hideStillWatching';

function stripMessages(container) {
  if (!container || !Array.isArray(container.messages)) return false;

  const kept = container.messages.filter((entry) => !entry?.youThereRenderer);
  if (kept.length === container.messages.length) return false;

  container.messages = kept;
  return true;
}

// YouTube sends its "Still watching?" question along with every player response
// as messages[].youThereRenderer; the page pauses the video and shows it after a
// long time without key presses. Without the entry the video simply plays on.
export function stripStillWatching(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;

  const direct = stripMessages(value);
  return stripMessages(value.playerResponse) || direct;
}
