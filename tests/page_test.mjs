// Two people with a phone-sized browser each open the trading page and trade with each other. Then
// one of them reloads, opens a second tab, and the season is reset under them.
// Needs Node 22, Chrome or Edge (path in CHROME if it is not found), and a running relay.
// Usage: node tests/page_test.mjs [folder for screenshots]
// PAGE=address tests a page somewhere else, without the admin commands.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const url = process.env.PAGE ?? 'http://127.0.0.1:8080/';
const pictures = process.argv[2];
const chrome = [process.env.CHROME, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium'].find(path => path && existsSync(path));
assert.ok(chrome, 'no browser found, set CHROME to its path');

const wait = ms => new Promise(done => setTimeout(done, ms));
const profile = mkdtempSync(join(tmpdir(), 'page-test-'));
const browser = spawn(chrome, ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`, 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
const endpoint = await new Promise(found => {
  let text = '';
  browser.stderr.on('data', data => { text += data; const match = text.match(/ws:\/\/\S+/); if (match) found(match[0]); });
});
process.on('exit', () => { browser.kill(); });

// The browser's debugging protocol over one connection. Each page is a session.
const socket = new WebSocket(endpoint);
await new Promise(open => { socket.onopen = open; });
let next = 1;
const waiting = new Map();
const problems = [];
socket.onmessage = ({ data }) => {
  const message = JSON.parse(data);
  if (message.id) { waiting.get(message.id)(message); waiting.delete(message.id); }
  if (message.method === 'Runtime.exceptionThrown') problems.push(message.params.exceptionDetails.exception?.description ?? message.params.exceptionDetails.text);
  if (message.method === 'Log.entryAdded' && message.params.entry.level === 'error') problems.push(message.params.entry.text);
};
const command = (method, params = {}, sessionId) => new Promise((done, fail) => {
  const id = next++;
  waiting.set(id, ({ result, error }) => (error ? fail(new Error(`${method}: ${error.message}`)) : done(result)));
  socket.send(JSON.stringify({ id, method, params, sessionId }));
});

class Page {
  static async open(context, width = 390, height = 780) {
    const page = new Page();
    const { targetId } = await command('Target.createTarget', { url: 'about:blank', browserContextId: context });
    page.session = (await command('Target.attachToTarget', { targetId, flatten: true })).sessionId;
    for (const domain of ['Page', 'Runtime', 'Log']) await page.do(`${domain}.enable`);
    await page.size(width, height);
    await page.do('Page.navigate', { url });
    return page;
  }
  do(method, params) { return command(method, params, this.session); }
  size(width, height) { return this.do('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 2, mobile: width < 700 }); }
  theme(value) { return this.do('Emulation.setEmulatedMedia', { features: [{ name: 'prefers-color-scheme', value }] }); }
  async js(expression) {
    const { result, exceptionDetails } = await this.do('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true });
    assert.ok(!exceptionDetails, exceptionDetails?.exception?.description);
    return result.value;
  }
  text(id) { return this.js(`document.getElementById('${id}').textContent.trim()`); }
  async until(what, expression, seconds = 10) {
    for (let i = 0; i < seconds * 20; ++i) {
      if (await this.js(expression).catch(() => false)) return;  // it throws while a page loads
      await wait(50);
    }
    assert.fail(`${what} did not happen. State: ${await this.text('state')}. Outcome: ${await this.text('outcome')}`);
  }
  state(name, seconds) { return this.until(`state "${name}"`, `document.getElementById('state').dataset.name === '${name}'`, seconds); }
  // A real tap in the middle of the element, so something lying on top of it would be noticed.
  async tap(selector) {
    const spot = await this.js(`(() => { const e = document.querySelector(${JSON.stringify(selector)}); e.scrollIntoView({ block: 'center' }); const b = e.getBoundingClientRect(); return { x: b.x + b.width / 2, y: b.y + b.height / 2 }; })()`);
    for (const type of ['mousePressed', 'mouseReleased']) await this.do('Input.dispatchMouseEvent', { type, ...spot, button: 'left', clickCount: 1 });
  }
  async type(id, value) {
    await this.js(`document.getElementById('${id}').select()`);
    await this.do('Input.insertText', { text: String(value) });
  }
  async picture(name, whole = false) {
    if (!pictures) return;
    const { data } = await this.do('Page.captureScreenshot', { captureBeyondViewport: whole, ...(whole && { clip: { ...(await this.js('({x:0,y:0,width:innerWidth,height:document.documentElement.scrollHeight})')), scale: 1 } }) });
    writeFileSync(join(pictures, `${name}.png`), Buffer.from(data, 'base64'));
  }
}
const fits = page => page.js('document.documentElement.scrollWidth <= innerWidth');
const newPerson = async () => (await command('Target.createBrowserContext')).browserContextId;

const [homeA, homeB] = [await newPerson(), await newPerson()];
const a = await Page.open(homeA);
const b = await Page.open(homeB);
await a.theme('dark');
await b.theme('light');
await a.state('live');
await b.state('live');
await a.until('a two-sided market', `/Sell now at \\d+, buy now at \\d+/.test(document.getElementById('gap').textContent)`);
const nameA = await a.js(`document.querySelector('#name b').textContent`);
const nameB = await b.js(`document.querySelector('#name b').textContent`);
console.log(`ok   ${nameA} and ${nameB} are in: ${(await a.text('state')).replace(/\s+/g, ' ')}`);
assert.ok(await a.js(`document.getElementById('submit').getBoundingClientRect().bottom <= innerHeight`), 'the whole order form must fit on the first screen of a phone');

// A offers inside the gap, B takes it at that price. A bot can be faster, so allow a few tries.
let traded = false;
for (let i = 0; i < 6 && !traded; ++i) {
  const price = Number((await a.text('gap')).match(/\d+/)[0]) + 1;
  await a.tap('[value=sell]');
  await a.tap('[value=limit]');
  await a.type('limit', price);
  await a.type('quantity', 3);
  await a.tap('#submit');
  await a.until('an answer', `/ms there and back|took it/.test(document.getElementById('outcome').textContent)`);
  if (i === 0) for (const page of [a, b]) { await page.js('scrollTo(0, 0)'); await wait(150); await page.picture(page === a ? 'phone-dark' : 'phone-light'); }
  await b.until('the offer', `[...document.querySelectorAll('#sells b')].some(e => e.textContent === '${price}')`, 1).catch(() => {});
  await b.tap('[value=buy]');
  await b.tap('[value=limit]');
  await b.type('limit', price);
  await b.type('quantity', 3);
  await b.tap('#submit');
  await b.until('an answer', `/Bought|waiting/.test(document.getElementById('outcome').textContent)`);
  await wait(400);
  traded = /sold 3 at/.test(await a.text('outcome')) && (await a.text('outcome')).includes(`${nameB} took it`);
  if (!traded) for (const page of [a, b]) while (await page.js(`!!document.querySelector('#orders button:not(:disabled)')`)) { await page.tap('#orders button'); await wait(300); }
}
assert.ok(traded, 'the two pages never traded with each other');
console.log(`ok   A sees "${await a.text('outcome')}", B sees "${await b.text('outcome')}"`);

await b.tap('#buys .rung:first-child');
assert.equal(await b.js(`document.querySelector('input[name=kind]:checked').value`), 'limit');
await b.type('limit', 2);
await b.type('quantity', 7);
await b.tap('#submit');
await b.until('a waiting order', `document.getElementById('orders').textContent.includes('Buy 7 at 2')`);
await b.do('Page.reload');
await b.state('live');
assert.equal(await b.js(`document.querySelector('#name b').textContent`), nameB);
await b.until('the order after a reload', `document.getElementById('orders').textContent.includes('Buy 7 at 2')`);
// The list is updated many times while somebody moves through it with the keyboard.
await b.js(`document.querySelector('#orders button').focus()`);
await b.tap('[value=sell]');
await b.js(`document.querySelector('#orders button').focus(); receive.account(me.account)`);
assert.ok(await b.js(`document.activeElement.matches('#orders button')`), 'the focus must stay in the list');
// A cancel whose answer is lost with the connection must not block the button afterwards.
await b.js(`cancels.set(1, me.account.orders[0].order); showAccount(); socket.close(); lost(); showState()`);
assert.ok(await b.js(`document.getElementById('noOrders').hidden`), 'an unknown list is not an empty list');
await b.js('connect()');
await b.state('live');
await b.until('the order again', `document.querySelector('#orders button')?.textContent === 'Cancel'`);
await b.tap('#orders button');
await b.until('the cancelled order to go', `document.getElementById('orders').children.length === 0`);
console.log('ok   a waiting order survives a reload and can be cancelled');

// Two orders at once: the refusal of one must not hide what happened to the other.
await b.js(`receive.fill({ order: 9, side: 'buy', price: 101, quantity: 5, waiting: false, with: 'x' }); receive.fill({ order: 8, side: 'sell', price: 102, quantity: 4, waiting: true, with: 'x' }); tell(explain('too fast'), '', true)`);
await b.until('all the news together', `document.getElementById('outcome').textContent.includes('Bought 5 at 101. Your waiting order sold 4 at 102. Too fast.')`);

await b.tap('[value=buy]');
await b.type('quantity', '1.5');
assert.ok(await b.js(`document.getElementById('submit').disabled`));
await b.type('quantity', 1000);
await b.type('limit', 1023);
await wait(50);
await b.tap('#submit');
await b.until('a plain reason', `document.getElementById('outcome').textContent.includes('Not enough free cash')`);
console.log('ok   impossible orders are refused with a reason');

const second = await Page.open(homeB);
await second.state('live');
await b.state('replaced');
await wait(2500);
assert.equal(await second.js(`document.getElementById('state').dataset.name`), 'live', 'two tabs must not throw each other out');
await b.tap('#stateButton');
await b.state('live');
await second.state('replaced');
console.log('ok   a second tab takes over once, and only on request again');

for (const [width, height] of [[1440, 900], [900, 900], [390, 780], [360, 640], [320, 640]]) {
  await a.size(width, height);
  await wait(250);
  assert.ok(await fits(a), `the page is wider than ${width} px`);
  assert.ok(await a.js(`[...document.querySelectorAll('.top > *')].every((e, i, all) => !i || all[i - 1].getBoundingClientRect().right <= e.getBoundingClientRect().left) && document.querySelector('.top h1').scrollWidth <= document.querySelector('.brand').clientWidth`), `the header overlaps at ${width} px`);
  if (width !== 390) await a.picture(`dark-${width}`, width !== 1440);
}
for (const [width, height] of [[1152, 600], [1280, 640], [1366, 650], [1518, 778], [1920, 970]]) {
  await a.size(width, height);
  await wait(250);
  await a.picture(`window-${width}`);
  const hidden = await a.js(`[...document.querySelectorAll('html, .card')].filter(e => e.scrollHeight > e.clientHeight + 1 || e.getBoundingClientRect().bottom > innerHeight + 1).map(e => (e.id || e.className || 'page') + ' ' + e.scrollHeight + ' of ' + e.clientHeight)`);
  assert.deepEqual(hidden, [], `cut off or needs scrolling at ${width} x ${height}`);
}
await a.size(1440, 900);
await a.tap('#theme');
await a.js('scrollTo(0, 0)');
await a.until('a trade', `document.getElementById('trades').children.length > 8`, 30);
await wait(250);
await a.picture('light-1440');
await a.do('Page.navigate', { url: `${url}how-it-works` });
await wait(800);
assert.equal(await a.js(`document.documentElement.dataset.theme`), 'light', 'both pages share the theme');
await a.do('Page.navigate', { url });
await a.state('live');
console.log('ok   fits from 320 to 1440 px, the theme is remembered');

if (!process.env.PAGE && existsSync('secrets/admin_token')) {
  const admin = action => fetch(`${url}admin/${action}`, { method: 'POST', headers: { authorization: `Bearer ${readFileSync('secrets/admin_token', 'utf8').trim()}` } });
  assert.ok((await admin('pause')).ok);
  await a.state('paused');
  assert.ok(await a.js(`document.getElementById('submit').disabled`));
  await a.picture('paused');
  assert.ok((await admin('resume')).ok);
  await a.state('live');
  assert.ok((await admin('reset')).ok);
  await a.until('the news of a new season', `document.getElementById('outcome').textContent.includes('new season')`);
  await a.until('fresh cash', `document.getElementById('cash').textContent === '100,000'`);
  assert.equal(await a.text('worth'), '120,000');
  console.log('ok   pause and a new season reach the page');
}

assert.deepEqual(problems, [], 'the browser reported errors');
console.log('PASS');
browser.kill();
await wait(500);
rmSync(profile, { recursive: true, force: true, maxRetries: 5 });
process.exit(0);
