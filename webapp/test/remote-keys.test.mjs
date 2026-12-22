import test from 'node:test';
import assert from 'node:assert/strict';
import {
  DEFAULT_REMOTE_BINDINGS,
  REMOTE_KEYS,
  normalizeRemoteBindings,
  setRemoteBinding,
  remoteKeyForEvent
} from '../src/remote-keys.mjs';

test('defaults keep the shipped shortcuts and put the freeze frame on blue', () => {
  const b = normalizeRemoteBindings(undefined);
  assert.equal(b.digit0, 'subtitles');
  assert.equal(b.digit1, 'speedDown');
  assert.equal(b.digit3, 'speedUp');
  assert.equal(b.blue, 'freezeFrame');
  assert.equal(b.yellow, 'none');
  assert.deepEqual(Object.keys(b).sort(), REMOTE_KEYS.map((k) => k.id).sort());
});

test('normalize drops unknown keys and resets invalid actions', () => {
  const b = normalizeRemoteBindings({ blue: 'speedUp', red: 'freezeFrame', digit5: 'launchMissiles' });
  assert.equal(b.blue, 'speedUp');
  assert.equal(b.red, undefined);
  assert.equal(b.digit5, DEFAULT_REMOTE_BINDINGS.digit5);
});

test('setRemoteBinding changes one key and leaves the input untouched', () => {
  const before = normalizeRemoteBindings({});
  const after = setRemoteBinding(before, 'yellow', 'freezeFrame');
  assert.equal(after.yellow, 'freezeFrame');
  assert.equal(before.yellow, 'none');
  assert.equal(after.blue, 'freezeFrame');
  assert.deepEqual(setRemoteBinding(before, 'red', 'speedUp'), before);
  assert.deepEqual(setRemoteBinding(before, 'blue', 'bogus'), before);
});

test('remoteKeyForEvent recognises webOS and Cobalt key codes', () => {
  assert.equal(remoteKeyForEvent({ keyCode: 406 }).id, 'blue');
  assert.equal(remoteKeyForEvent({ keyCode: 191 }).id, 'blue');
  assert.equal(remoteKeyForEvent({ keyCode: 405 }).id, 'yellow');
  assert.equal(remoteKeyForEvent({ keyCode: 170 }).id, 'yellow');
  assert.equal(remoteKeyForEvent({ keyCode: 48 }).id, 'digit0');
  assert.equal(remoteKeyForEvent({ keyCode: 57 }).id, 'digit9');
  assert.equal(remoteKeyForEvent({ key: '7' }).id, 'digit7');
  assert.equal(remoteKeyForEvent({ code: 'Digit4' }).id, 'digit4');
  assert.equal(remoteKeyForEvent({ keyCode: 403 }), null); // red: native
  assert.equal(remoteKeyForEvent({ keyCode: 404 }), null); // green: settings
  assert.equal(remoteKeyForEvent(null), null);
});
