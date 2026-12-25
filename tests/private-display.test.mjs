import test from 'node:test';
import assert from 'node:assert/strict';
import { privateTransport } from '../web/api.js';

test('a missing display reply checks host state before retrying', async t => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const sent = [];
  const rpc = privateTransport(message => sent.push(JSON.parse(message)), assert.fail, () => {
    rpc.pause();
    sent.push('sync');
  });
  const created = rpc.call('create', {width: 800, height: 600, hiDPI: false});
  t.mock.timers.tick(12000);
  assert.deepEqual(sent.map(m => m.op || m), ['create', 'sync']);
  rpc.resume({last: {t: 'result', id: 1, status: 200, body: {id: 'temporary'}}});
  assert.deepEqual(await created, {id: 'temporary'});
  assert.equal(sent.length, 2);
});
