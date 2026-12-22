// User-assignable remote keys (GREEN menu -> Remote control).
//
// RED is not listed: in this build the native runtime owns RED for the
// Screen Off / visualizer gestures, so it never reaches the web app. BLUE,
// YELLOW and the digits do, and each can be given one of REMOTE_ACTIONS.

export const REMOTE_ACTIONS = ['none', 'freezeFrame', 'speedDown', 'speedUp', 'subtitles'];

// id, DOM key codes (webOS / Cobalt variants), DOM `key` names.
export const REMOTE_KEYS = [
  { id: 'blue', codes: [406, 191], keys: ['ColorF3Blue', 'Blue'] },
  { id: 'yellow', codes: [405, 170], keys: ['ColorF2Yellow', 'Yellow'] },
  ...Array.from({ length: 10 }, (_, digit) => ({
    id: 'digit' + digit,
    codes: [48 + digit],
    keys: [String(digit)],
    digit: true
  }))
];

// Keeps the shortcuts the app shipped with (0 subtitles, 1/3 speed) and puts
// the freeze frame on BLUE, which the native runtime no longer consumes.
export const DEFAULT_REMOTE_BINDINGS = Object.freeze({
  blue: 'freezeFrame',
  yellow: 'none',
  digit0: 'subtitles',
  digit1: 'speedDown',
  digit2: 'none',
  digit3: 'speedUp',
  digit4: 'none',
  digit5: 'none',
  digit6: 'none',
  digit7: 'none',
  digit8: 'none',
  digit9: 'none'
});

/** A complete binding map: unknown keys dropped, invalid actions reset to their default. */
export function normalizeRemoteBindings(value) {
  const source = value && typeof value === 'object' ? value : {};
  const result = {};
  for (const key of REMOTE_KEYS) {
    const action = source[key.id];
    result[key.id] = REMOTE_ACTIONS.includes(action) ? action : DEFAULT_REMOTE_BINDINGS[key.id];
  }
  return result;
}

/** Returns a new map with `keyId` bound to `action`; other keys are kept. */
export function setRemoteBinding(bindings, keyId, action) {
  const next = normalizeRemoteBindings(bindings);
  if (Object.prototype.hasOwnProperty.call(next, keyId) && REMOTE_ACTIONS.includes(action)) {
    next[keyId] = action;
  }
  return next;
}

/** The REMOTE_KEYS entry a keyboard event belongs to, or null. */
export function remoteKeyForEvent(evt) {
  if (!evt) return null;
  const code = evt.keyCode || evt.which || 0;
  const name = evt.key || '';
  for (const key of REMOTE_KEYS) {
    if (key.codes.includes(code) || (name && key.keys.includes(name))) return key;
    if (key.digit && evt.code === 'Digit' + key.id.slice(5)) return key;
  }
  return null;
}
