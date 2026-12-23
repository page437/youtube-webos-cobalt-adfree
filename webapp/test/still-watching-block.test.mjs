import assert from 'node:assert/strict';
import test from 'node:test';

import { stripStillWatching } from '../src/still-watching-block.mjs';

test('removes only the still-watching question', () => {
  const other = { mealbarPromoRenderer: {} };
  const response = {
    videoDetails: { videoId: 'x' },
    messages: [{ youThereRenderer: { configData: {} } }, other]
  };
  assert.equal(stripStillWatching(response), true);
  assert.deepEqual(response, { videoDetails: { videoId: 'x' }, messages: [other] });
  assert.equal(stripStillWatching(response), false);
});

test('handles wrapped player responses and unrelated values', () => {
  const wrapped = { playerResponse: { messages: [{ youThereRenderer: {} }] } };
  assert.equal(stripStillWatching(wrapped), true);
  assert.deepEqual(wrapped.playerResponse.messages, []);
  [null, 1, 'x', [], {}, { messages: 'x' }, { messages: [null] }].forEach((v) =>
    assert.equal(stripStillWatching(v), false)
  );
});
