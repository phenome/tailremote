import assert from 'node:assert/strict';
import test from 'node:test';
import { bytePump } from '../web/private-bytes.js';

test('one chunk in flight, backpressure retries without rereading, wait for cumulative ACK before end', async () => {
  const sent = [];
  let reads = 0, blocked = true;
  const api = {epoch: () => 7, send(l,e,i,op,body) {
    if (op === 'chunk' && blocked) { blocked = false; return false; }
    sent.push([op, body]);
    return true;
  }};
  let result;
  const pump = bytePump({api, lane:'file', epoch:7, id:3, size:3,
    read() { reads++; return Uint8Array.of(0,1,2); }, complete: v => result = v, fail: assert.fail});
  const reply = (op, body) => pump.receive({lane:'file',epoch:7,id:3,op,body});
  pump.start('put',{size:3});
  reply('ready',{size:3});
  await new Promise(r => setTimeout(r, 70));
  assert.deepEqual(sent,[['put',{size:3}],['chunk',{offset:0,data:'AAEC'}]]);
  assert.equal(reads,1);
  reply('ack',{next:3});
  assert.deepEqual(sent.at(-1),['end',{}]);
  reply('done',{ok:true,value:{name:'ok'}});
  assert.deepEqual(result,{name:'ok'});
});

test('a canceled download never acknowledges a delayed write or consumes a malformed chunk', async () => {
  for (const data of ['YWJ=', 'YWI=']) {
    let release, writes = 0;
    const sent = [];
    const api = {epoch: () => 2, send(...args) { sent.push(args[3]); return true; }};
    const pump = bytePump({api,lane:'file',epoch:2,id:4,size:2,
      write() { writes++; return new Promise(resolve => release = resolve); },
      consume:assert.fail, complete:assert.fail, fail:() => {}});
    const reply = (op, body) => pump.receive({lane:'file',epoch:2,id:4,op,body});
    pump.start('get',{});
    await reply('ready',{size:2});
    const pending = reply('chunk',{offset:0,data});
    pump.cancel();
    release?.();
    await pending;
    assert.equal(writes, data === 'YWI=' ? 1 : 0);
    assert.deepEqual(sent,['get','cancel']);
  }
});

test('cancellation retries under pressure but drops the cancel on an epoch change', async () => {
  for (const reset of [true,false]) {
    let epoch = 1, blocked = true;
    const sent = [];
    const api = {epoch:()=>epoch,send(l,e,i,op) {
      if (op === 'cancel' && blocked) { blocked = false; return false; }
      sent.push(op);
      return true;
    }};
    const pump = bytePump({api,lane:'clip',epoch,id:2,size:1,read:assert.fail,complete:assert.fail,fail:()=>{}});
    pump.start('put',{size:1,htmlBytes:0});
    pump.cancel();
    if (reset) epoch++;
    await new Promise(r=>setTimeout(r,60));
    assert.deepEqual(sent, reset ? ['put'] : ['put','cancel']);
  }
});
