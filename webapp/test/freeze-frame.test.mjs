import assert from 'node:assert/strict';
import test from 'node:test';
import { captureFrame, currentVideoId } from '../src/freeze-frame.mjs';

test('reads the video id from the TV app route', () => {
  assert.equal(currentVideoId('https://www.youtube.com/tv#/watch?v=dQw4w9WgXcQ&list=x'), 'dQw4w9WgXcQ');
  assert.equal(currentVideoId('https://www.youtube.com/tv#/browse'), null);
  assert.equal(currentVideoId(null), null);
});

test('uses the native frame when the build has the capture hook', () => {
  const url = 'data:image/jpeg;base64,/9j/';
  assert.equal(captureFrame({ ytafCaptureFrame: () => url }), url);
});

test('falls back when the hook is missing, fails or throws', () => {
  assert.equal(captureFrame(undefined), null);
  assert.equal(captureFrame({}), null);
  assert.equal(captureFrame({ ytafCaptureFrame: () => '' }), null);
  assert.equal(captureFrame({ ytafCaptureFrame: () => 'file:///tmp/x.jpg' }), null);
  assert.equal(captureFrame({ ytafCaptureFrame: () => { throw new Error('denied'); } }), null);
});
