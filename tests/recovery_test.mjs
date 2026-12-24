// Watches a visitor while someone restarts the board or cuts its Wi-Fi. Prints what they see.
// Usage: node tests/recovery_test.mjs reboot|wifi, then do it within a minute.
import assert from 'node:assert/strict';

const kind = process.argv[2];
const socket = new WebSocket('ws://127.0.0.1:8080/ws');
const seen = {};
const start = performance.now();
const say = text => console.log(`${((performance.now() - start) / 1000).toFixed(1)} s  ${text}`);
const until = async (what, test) => {
  for (let i = 0; i < 12000; ++i) {
    if (test()) return say(what);
    await new Promise(done => setTimeout(done, 10));
  }
  assert.fail(`never happened: ${what}`);
};
socket.onmessage = ({ data }) => {
  const message = JSON.parse(data);
  seen[message.type] = message;
};
const send = message => socket.send(JSON.stringify(message));

await until('connected', () => seen.status?.online);
send({ type: 'hello' });
await until('account open', () => seen.account);
send({ type: 'order', id: 1, side: 'buy', kind: 'limit', price: 7, quantity: 9 });
await until('an order rests at price 7', () => seen.account.orders.length === 1);
const before = { ...seen.status, order: seen.account.orders[0].order };
delete seen.account;
say(`READY for ${kind}`);
await until('the chip went offline', () => !seen.status.online);
send({ type: 'order', id: 2, side: 'buy', kind: 'limit', price: 8, quantity: 1 });
await until('an order is refused meanwhile', () => seen.result?.id === 2 && seen.result.reason === 'chip is offline');
await until('the chip is back', () => seen.status.online);
if (kind === 'reboot') {
  await until('a new season with a fresh account', () => seen.status.season === before.season + 1 && seen.account);
  assert.equal(seen.status.crashes, before.crashes + 1);
  assert.equal(seen.account.orders.length, 0);
  assert.equal(seen.account.cash, 100000);
} else {
  assert.equal(seen.status.season, before.season);
  assert.equal(seen.status.crashes, before.crashes);
  send({ type: 'cancel', id: 3, order: before.order });
  await until('the old order was still there and is cancelled', () => seen.result?.id === 3 && seen.result.ok);
  await until('the money is free again', () => seen.account?.cash === 100000 && seen.account.orders.length === 0);
}
send({ type: 'order', id: 4, side: 'buy', kind: 'limit', price: 7, quantity: 9 });
await until('new orders work', () => seen.result?.id === 4 && seen.result.ok);
console.log('PASS');
process.exit(0);
