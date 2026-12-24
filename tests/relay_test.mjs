// Plays two visitors and one attacker against a running relay, with the real chip or with --sim.
// Needs Node 22 or newer, which has WebSocket built in.
// Usage: node tests/relay_test.mjs [round trips to time, default 20]
// With LAN=address of a relay started with --lan, it also checks that a phone cannot lie about its address.
import assert from 'node:assert/strict';

const url = 'ws://127.0.0.1:8080/ws';
const roundTrips = Number(process.argv[2] ?? 20);
const wait = ms => new Promise(done => setTimeout(done, ms));

class Browser {
  constructor(options) {
    this.messages = [];
    this.levelsSeen = new Map();
    this.closed = false;
    this.nextId = 1;
    this.socket = new WebSocket(url, options);
    this.socket.onclose = ({ code }) => { this.closed = code; };
    this.socket.onmessage = ({ data }) => {
      const message = JSON.parse(data);
      message.at = performance.now();
      this[message.type] = message;  // the latest of each type
      if (message.type === 'book') this.levelsSeen.clear();
      for (const [side, price, quantity] of (/^(book|levels)$/.test(message.type) ? message.levels : [])) {
        this.levelsSeen.set(`${side} ${price}`, quantity);
      }
      this.messages.push(message);
    };
  }
  // The first message that matches, from the past or within five seconds.
  async see(what, matches) {
    for (let i = 0; i < 1000; ++i) {
      const found = this.messages.find(matches);
      if (found) return found;
      await wait(5);
    }
    assert.fail(`never saw ${what}, last messages: ${JSON.stringify(this.messages.slice(-5))}`);
  }
  send(message) { this.socket.send(typeof message === 'string' ? message : JSON.stringify(message)); }
  async ask(message) {
    const id = this.nextId++;
    this.send({ ...message, id });
    return this.see(`a result for ${JSON.stringify(message)}`, m => m.type === 'result' && m.id === id);
  }
  async enter(token) {
    await this.see('the status', m => m.type === 'status');
    this.send({ type: 'hello', token });
    const welcome = await this.see('a welcome', m => m.type === 'welcome');
    await this.see('an open account', m => m.type === 'account');
    return welcome;
  }
  best(side) {
    const prices = [...this.levelsSeen].filter(([key, quantity]) => quantity && key.startsWith(side)).map(([key]) => +key.split(' ')[1]);
    return side === 'buy' ? Math.max(...prices) : Math.min(...prices);
  }
  worth() { return this.account.cash + this.account.cash_reserved; }
  shares() { return this.account.shares + this.account.shares_reserved; }
}

const a = new Browser();
const b = new Browser();
const alice = await a.enter();
const bob = await b.enter();
assert.notEqual(alice.token, bob.token);
await wait(1500);  // the market maker quotes once a second
assert.ok(a.best('buy') < a.best('sell'), 'the book must not be crossed');
console.log(`ok   two visitors, ${a.status.simulated ? 'SIMULATED chip' : 'real chip'}, best ${a.best('buy')} / ${a.best('sell')}`);

// Alice offers inside the spread and Bob takes it. A bot can be faster, so allow a few tries.
let trade;
for (let i = 0; i < 5 && !trade; ++i) {
  const price = a.best('buy') + 1;
  const cash = b.worth(), shares = b.shares();
  assert.ok((await a.ask({ type: 'order', side: 'sell', kind: 'limit', price, quantity: 3 })).ok);
  assert.ok((await b.ask({ type: 'order', side: 'buy', kind: 'ioc', price, quantity: 3 })).ok);
  await wait(400);
  trade = b.messages.filter(m => m.type === 'trades').flatMap(m => m.trades).find(t => t.seller === alice.name && t.buyer === bob.name && t.quantity === 3);
  if (trade) {
    assert.equal(b.worth(), cash - 3 * price);
    assert.equal(b.shares(), shares + 3);
    assert.ok(!b.fill.waiting && b.fill.with === alice.name && a.fill.waiting && a.fill.side === 'sell' && a.fill.quantity === 3);
  }
}
assert.ok(trade, 'the two visitors never traded');
console.log(`ok   ${trade.buyer} bought 3 from ${trade.seller} at ${trade.price}`);

const resting = await a.ask({ type: 'order', side: 'buy', kind: 'limit', price: 1, quantity: 1 });
assert.equal((await b.ask({ type: 'cancel', order: resting.order })).reason, 'not your order');
assert.ok((await a.ask({ type: 'cancel', order: resting.order })).ok);
assert.equal((await a.ask({ type: 'cancel', order: resting.order })).reason, 'unknown order');
console.log('ok   only the owner can cancel, and only once');

for (const bad of [
  { side: 'buy', kind: 'limit', price: 0, quantity: 1 }, { side: 'buy', kind: 'limit', price: 1024, quantity: 1 },
  { side: 'buy', kind: 'limit', price: 5.5, quantity: 1 }, { side: 'buy', kind: 'limit', price: '5', quantity: 1 },
  { side: 'buy', kind: 'limit', price: 5, quantity: 18446744073709551615 }, { side: 'up', kind: 'limit', price: 5, quantity: 1 },
  { side: 'buy', kind: 'stop', price: 5, quantity: 1 }, { side: ['buy'], kind: null, price: {}, quantity: [] },
]) assert.equal((await b.ask({ type: 'order', ...bad })).reason, 'bad order');
const c = new Browser();
await c.see('the status', m => m.type === 'status');
for (const junk of ['', 'x', 'null', '[]', '{"type":7}', '{"type":"order"}', '[[[[[[[[[[[[[[[[', '{"type":"hello","token":[1]', '"\\ud800"']) c.send(junk);
await wait(300);
assert.equal(c.messages.filter(m => m.type === 'error').length, 9);
c.send('x'.repeat(600));
await wait(300);
assert.ok(c.closed, 'an oversized message must close the connection');
console.log('ok   bad input is refused and harms nobody');

// One IPv6 customer owns all addresses that share the first half. Ten pages are the limit for them.
const crowd = Array.from({ length: 14 }, (_, i) => new WebSocket(url, { headers: { 'x-forwarded-for': `2001:db8:1:2::${i + 1}` } }));
const codes = [];
crowd.forEach(socket => { socket.onclose = ({ code }) => codes.push(code); });
await wait(1000);
assert.deepEqual(codes, Array(4).fill(4002));
crowd.forEach(socket => socket.close());

// But twelve people one after the other from the same office all get in.
for (let i = 0; i < 12; ++i) {
  const guest = new Browser({ headers: { 'x-forwarded-for': '192.0.2.77' } });
  await guest.enter();
  guest.socket.close();
}

const waiting = [];
for (let i = 0; i < 9; ++i) {
  waiting.push(await b.ask({ type: 'order', side: 'buy', kind: 'limit', price: 1, quantity: 1 }));
  await wait(220);
}
assert.deepEqual(waiting.map(r => r.reason ?? 'ok'), [...Array(8).fill('ok'), 'too many open orders']);
for (const { order } of waiting.slice(0, 8)) {
  assert.ok((await b.ask({ type: 'cancel', order })).ok);
  await wait(220);
}
console.log('ok   nobody can take all pages, accounts or order slots');

await wait(3000);
const burst = await Promise.all(Array.from({ length: 15 }, () => b.ask({ type: 'order', side: 'buy', kind: 'ioc', price: 1, quantity: 1 })));
const refused = burst.filter(r => r.reason === 'too fast').length;
assert.ok(refused >= 4 && refused <= 5, `expected 4 or 5 of 15 refused, got ${refused}`);
console.log(`ok   ${refused} of 15 orders at once were too fast`);

const again = new Browser();
assert.equal((await again.enter(alice.token)).name, alice.name);
await wait(100);
assert.equal(a.closed, 4001, 'the older tab must be closed, with the code that tells it to stay closed');
assert.equal(again.shares(), a.shares());
console.log('ok   the same token gets the same account back');

const page = 'http://127.0.0.1:8080';
for (const [path, type] of [['/', 'text/html'], ['/app.js', 'text/javascript'], ['/geist.woff2', 'font/woff2'], ['/how-it-works', 'text/html']]) {
  const answer = await fetch(page + path);
  assert.ok(answer.ok && answer.headers.get('content-type').startsWith(type) && answer.headers.get('content-security-policy'), path);
}
for (const path of ['/secrets/admin_token', '/..%2fsecrets/admin_token', '/web/index.html', '/index.html', '/admin/pause']) {
  assert.equal((await fetch(page + path)).status, 404, path);
}
const { readFileSync } = await import('node:fs');
const authorization = `Bearer ${readFileSync('secrets/admin_token', 'utf8').trim()}`;
assert.equal((await fetch(`${page}/admin/resume`, { method: 'POST' })).status, 401);
assert.equal((await fetch(`${page}/admin/resume`, { method: 'POST', headers: { authorization, 'x-forwarded-for': '203.0.113.9' } })).status, 401);
if (process.env.LAN) {
  const lan = `${process.env.LAN}:8080`;
  assert.equal((await fetch(`http://${lan}/admin/resume`, { method: 'POST', headers: { authorization } })).status, 401);
  const liars = Array.from({ length: 14 }, (_, i) => new WebSocket(`ws://${lan}/ws`, { headers: { 'x-forwarded-for': `198.51.100.${i}` } }));
  await wait(1000);
  assert.equal(liars.filter(socket => socket.readyState === WebSocket.OPEN).length, 10);
  liars.forEach(socket => socket.close());
}
console.log(`ok   only the page's own files, admin only from this machine${process.env.LAN ? ', phones cannot fake their address' : ''}`);

await wait(3000);
const times = [];
for (let i = 0; i < roundTrips; ++i) {
  const start = performance.now();
  const result = await again.ask({ type: 'order', side: 'buy', kind: 'ioc', price: 1, quantity: 1 });
  assert.ok(result.ok, result.reason);
  times.push(result.at - start);
  await wait(230);
}
times.sort((x, y) => x - y);
const at = share => times[Math.min(times.length - 1, Math.ceil(times.length * share) - 1)].toFixed(1);
console.log(`ok   browser to chip and back, ${roundTrips} orders: half ${at(0.5)} ms, 95% ${at(0.95)} ms, slowest ${at(1)} ms`);
if (again.chip) console.log(`     chip: ${JSON.stringify(again.chip)}`);
console.log('PASS');
process.exit(0);
