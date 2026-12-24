// @ts-check
// The trading page. Shows what the relay says and sends orders. It decides nothing itself: the chip
// does. The messages are described in docs/PROTOCOL.md. Text from messages only ever goes into
// textContent, never into HTML.
'use strict';

/** @typedef {{price:number, quantity:number, side:'buy'|'sell', buyer:string, seller:string}} Trade */
/** @typedef {{order:number, side:'buy'|'sell', price:number, remaining:number}} WaitingOrder */

const LEVELS = 5;          // rungs on each side of the ladder, phones show 4
const LINE_TRADES = 150;   // trades in the price line
const TAPE_TRADES = 30;    // shown as far as they fit, 12 where the page scrolls
const SILENCE_MS = 5000;   // the relay says something every second, so this means a dead connection
const HANDSHAKE_MS = 15000;
const CLOSED_REPLACED = 4001, CLOSED_TOO_MANY = 4002;  // see lobby.hpp

// Another server when this page lives on GitHub Pages, else the one it came from.
const elsewhere = /** @type {HTMLMetaElement} */ (document.querySelector('meta[name=relay]')).content;
const RELAY = elsewhere ? `wss://${elsewhere}/ws` : `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/ws`;

const $ = id => /** @type {HTMLElement} */ (document.getElementById(id));
const input = id => /** @type {HTMLInputElement} */ (document.getElementById(id));
const number = new Intl.NumberFormat('en-US');
const calm = matchMedia('(prefers-reduced-motion: reduce)');
const capital = text => text.charAt(0).toUpperCase() + text.slice(1);

/** Makes an element with text. */
function make(tag, text = '', className = '') {
  const element = document.createElement(tag);
  element.textContent = text;
  if (className) element.className = className;
  return element;
}

// What the relay has told this page.
const market = {
  status: null,
  /** @type {Map<number, number>} */ buy: new Map(),
  /** @type {Map<number, number>} */ sell: new Map(),
  /** @type {Trade[]} */ trades: [],
};
const me = { name: '', spectator: false, idle: false, /** @type {any} */ account: null };

// ---------------------------------------------------------------------------------------------
// Connection
// ---------------------------------------------------------------------------------------------

/** @type {WebSocket|null} */ let socket = null;
let lastMessage = 0;
let attempts = 0;
let retry = 0;
let stopped = '';          // why the page must not reconnect by itself
let tradesAreHistory = true;  // the first trades message after connecting is old news

/** @type {string|undefined} */ let token;
let remembered = false;    // the token is also stored for the next visit
try { token = localStorage.getItem('token') ?? undefined; } catch { /* storage is off */ }
function keepToken(value) {
  token = value;
  try { localStorage.setItem('token', value); remembered = true; } catch { remembered = false; }
}

const sendHello = () => socket?.send(JSON.stringify({ type: 'hello', token }));

function connect() {
  clearTimeout(retry);
  if (socket) { socket.onclose = null; socket.close(); }
  stopped = '';
  me.idle = false;
  tradesAreHistory = true;
  lastMessage = Date.now();
  socket = new WebSocket(RELAY);
  socket.onopen = sendHello;
  socket.onmessage = event => {
    lastMessage = Date.now();
    attempts = 0;
    const message = JSON.parse(event.data);
    receive[message.type]?.(message);
  };
  socket.onclose = event => {
    if (event.code === CLOSED_REPLACED) stop('replaced');
    else if (event.code === CLOSED_TOO_MANY) stop('crowded');
    else reconnect();
  };
  showState();
}

/** Forgets the connection and everything that only it could still answer. */
function lost() {
  if (socket) { socket.onclose = null; socket.close(); }
  socket = null;
  market.status = null;
  me.account = null;
  cancels.clear();
  // Never send an order again by itself: it may have reached the chip.
  forgetNews();
  if (pending) say('The connection broke before the answer came.', 'Check your balance and waiting orders before you try again.', true);
  pending = null;
  showAccount();
}

function reconnect() {
  lost();
  // Wait longer each time, and not in step with everybody else who lost the same relay.
  const wait = Math.min(15000, 1000 * 2 ** attempts++) * (0.7 + Math.random() * 0.6);
  clearTimeout(retry);
  retry = setTimeout(connect, wait);
  showState();
}

function stop(why) {
  lost();
  stopped = why;
  showState();
}

setInterval(() => {
  const patience = socket?.readyState === WebSocket.CONNECTING ? HANDSHAKE_MS : SILENCE_MS;
  if (socket && Date.now() - lastMessage > patience) reconnect();
}, 1000);
document.addEventListener('visibilitychange', () => {
  if (!document.hidden && !socket && !stopped) connect();  // a phone that was put away
});

const receive = {
  status(message) {
    market.status = message;
    if (season !== null && message.season !== season) {
      market.trades = [];
      showTrades();
      pending = null;
      forgetNews();
      say(message.crashes > crashesBefore ? 'The chip restarted, so its memory is empty.' : 'A new season has started.',
        'Everybody begins again with 100,000 in fake cash and 200 shares.');
    }
    if (season !== message.season) crashesBefore = message.crashes;
    season = message.season;
    $('crashes').textContent = message.crashes;
    showState();
  },
  welcome(message) {
    keepToken(message.token);
    if (me.name && me.name !== message.name) say(`You are ${message.name} now.`, 'The server restarted and gave everybody a new account.');
    me.name = message.name;
    me.spectator = message.spectator;
    showState();
    showAccount();
  },
  book(message) {
    market.buy.clear();
    market.sell.clear();
    receive.levels(message);
  },
  levels(message) {
    for (const [side, price, quantity] of message.levels) {
      if (quantity) market[side].set(price, quantity);
      else market[side].delete(price);
    }
    showLadder();
  },
  trades(message) {
    if (tradesAreHistory) market.trades = [];
    market.trades.push(...message.trades);
    market.trades.splice(0, market.trades.length - LINE_TRADES);
    if (!tradesAreHistory) for (const trade of message.trades) flash(trade.side);
    tradesAreHistory = false;
    showTrades();
    showWorth();
  },
  account(message) {
    me.account = message;
    showAccount();
    showLadder();
    showState();
  },
  idle() {
    me.idle = true;
    me.account = null;
    forgetNews();
    showState();
    showAccount();
  },
  result(message) { answered(message); },
  fill(message) {
    const entry = newsOf(message.order, { side: message.side, waiting: message.waiting });
    entry.filled += message.quantity;
    entry.paid += message.quantity * message.price;
    entry.with = message.with;
  },
  cancelled(message) { newsOf(message.order).dropped = message; },
  // The relay refused a message without looking at it, so it cannot say which one.
  error(message) {
    if (message.error.startsWith('too many visitors')) return stop('crowded');
    if (!me.account && !me.idle) return void setTimeout(sendHello, 2000);
    if (pending || cancels.size) say('That was not confirmed.', 'Check your balance and waiting orders before you try again.', true);
    pending = null;
    cancels.clear();
    showForm();
    showAccount();
  },
  leaders(message) { showLeaders(message.leaders); },
  chip(message) { showChip(message); },
};
/** @type {number|null} */ let season = null;
let crashesBefore = 0;  // when this season began. The relay counts a crash before it opens the new season

// ---------------------------------------------------------------------------------------------
// Orders
// ---------------------------------------------------------------------------------------------

// A random start, so a late answer from before a reload cannot match a new order.
let nextId = Math.floor(Math.random() * 1e9);
/** The order that has no answer yet. @type {any} */ let pending = null;
/** Cancels without an answer: request number to order number. @type {Map<number, number>} */
const cancels = new Map();

const chosen = name => /** @type {HTMLInputElement} */ (document.querySelector(`input[name=${name}]:checked`)).value;
/** The whole number in a field, or null when it is not in range. */
function whole(id, max) {
  const text = input(id).value.trim();
  const value = /^\d{1,4}$/.test(text) ? Number(text) : 0;
  return value >= 1 && value <= max ? value : null;
}
const canTrade = () => Boolean(socket && market.status?.online && !market.status.paused && me.account);
const best = side => (market[side].size ? (side === 'buy' ? Math.max : Math.min)(...market[side].keys()) : null);

function readForm() {
  const side = /** @type {'buy'|'sell'} */ (chosen('side'));
  const kind = chosen('kind');
  return { side, kind, quantity: whole('quantity', 1000), price: kind === 'limit' ? whole('limit', 1023) : null };
}

$('form').addEventListener('submit', event => {
  event.preventDefault();
  const order = readForm();
  if (!canTrade() || !order.quantity || (order.kind === 'limit' && !order.price) || pending) return;
  const id = nextId++;
  pending = { ...order, id, start: performance.now() };
  const message = { type: 'order', id, side: order.side, kind: order.kind, quantity: order.quantity };
  if (order.price) Object.assign(message, { price: order.price });
  socket?.send(JSON.stringify(message));
  showForm();
});

const REASONS = {
  'too fast': 'Too fast. Five orders a second is the limit.',
  'busy': 'The chip has its hands full. Try again in a moment.',
  'not enough cash': 'Not enough free cash for this order.',
  'not enough shares': 'You do not have that many free shares.',
  'nobody to trade with': 'Nobody is on the other side right now. Try your own price.',
  'too many open orders': 'You have 8 orders waiting. Cancel one first.',
  'chip is offline': 'The chip is offline, so nothing was sent.',
  'chip restarted': 'The chip restarted before it could answer.',
  'unknown order': 'That order is already gone.',
};
const explain = reason => REASONS[reason] ?? `${capital(reason)}.`;

function answered(message) {
  if (cancels.delete(message.id)) {
    tell(message.ok ? 'Order cancelled.' : explain(message.reason), '', !message.ok);
    return showAccount();
  }
  if (message.id !== pending?.id) return;
  const { side, quantity, price, start } = pending;
  pending = null;
  if (message.ok) {
    const trip = Math.round(performance.now() - start);
    Object.assign(newsOf(message.order), { side, quantity, price, trip });
    $('trip').textContent = `Your last order took ${trip} ms there and back.${market.status?.simulated ? '' : ' Nearly all of that is the network. The time inside the chip is above.'}`;
  } else {
    tell(explain(message.reason), 'This order bought and sold nothing.', true);
  }
  showForm();
}

// One order causes several messages a moment apart, and several orders can have news at once. So
// news is collected for each order and told together, and nothing overwrites anything.
/** @type {Map<number|string, any>} */ const news = new Map();
let telling = 0;
function newsOf(key, start = {}) {
  if (!news.has(key)) news.set(key, { filled: 0, paid: 0, ...start });
  telling ||= setTimeout(tellNews, 120);
  return news.get(key);
}
const tell = (text, detail, bad) => { newsOf(`note ${nextId++}`, { text, detail, bad }); };
function forgetNews() {
  clearTimeout(telling);
  telling = 0;
  news.clear();
  say('');
}

function tellNews() {
  telling = 0;
  const all = [...news.values()];
  news.clear();
  const details = all.map(n => n.detail ?? (n.waiting ? `${n.with} took it.` : n.trip === undefined ? '' : `${n.trip} ms there and back.`));
  say(all.map(sentence).join(' '), all.length === 1 ? details[0] : '', all.some(n => n.bad));
}

/** What happened to one order. */
function sentence({ text, side, quantity, price, filled, paid, dropped, waiting }) {
  if (text) return text;
  const parts = [];
  if (filled) {
    const average = paid / filled, at = Number.isInteger(average) ? average : average.toFixed(2);
    const verb = side === 'buy' ? 'bought' : 'sold';
    parts.push(waiting ? `Your waiting order ${verb} ${filled} at ${at}.` : `${capital(verb)} ${filled} at ${at}.`);
  }
  const rest = quantity - filled - (dropped?.quantity ?? 0);
  if (rest > 0 && price) parts.push(`${rest} waiting to ${side} at ${price}.`);
  if (dropped) parts.push(`${dropped.quantity} not traded: ${dropped.reason}.`);
  return parts.join(' ');
}

function say(text, detail = '', bad = false) {
  const line = $('outcome');
  line.replaceChildren(text, ...(detail ? [' ', make('span', detail)] : []));
  line.classList.toggle('bad', bad);
}

function cancel(order) {
  const id = nextId++;
  cancels.set(id, order);
  socket?.send(JSON.stringify({ type: 'cancel', id, order }));
  showAccount();
}

// ---------------------------------------------------------------------------------------------
// What the page shows
// ---------------------------------------------------------------------------------------------

function showState() {
  const { status } = market;
  const states = {
    replaced: ['off', 'Open in another tab', 'This account now lives there.', 'Use it here'],
    crowded: ['off', 'Too many pages', 'Too many pages are open from your address.', 'Try again'],
    connecting: ['wait', 'Connecting', attempts > 1 ? 'The server does not answer yet. Still trying.' : ''],
    offline: ['off', 'Chip offline', 'Trading waits. Your orders are safe unless the chip has restarted.'],
    paused: ['wait', 'Trading paused', 'The owner has paused the market for a moment.'],
    idle: ['wait', 'Still there?', 'Your account was given to somebody else after 30 quiet minutes.', 'Trade again'],
    spectator: ['wait', 'Watching', 'Every account is taken right now, so you can only watch.', 'Try again'],
    opening: ['wait', 'Opening your account', ''],
    live: ['live', status?.simulated ? 'Simulated chip' : 'Live', status?.simulated ? "The chip's program runs on a PC." : 'Trades are decided by a real ESP32-S3.'],
  };
  const name = stopped || (!status ? 'connecting' : !status.online ? 'offline' : me.idle ? 'idle'
    : me.name && me.spectator ? 'spectator' : status.paused ? 'paused' : !me.account ? 'opening' : 'live');
  const [kind, title, text, button = ''] = states[name];
  // Only touch what changed, or a screen reader would read it out again and again.
  if ($('state').dataset.name !== name || $('stateText').textContent !== text) {
    $('state').dataset.name = name;
    $('state').dataset.kind = kind;
    $('stateName').textContent = title;
    $('stateText').textContent = text;
    $('stateButton').textContent = button;
    $('stateButton').hidden = !button;
  }
  for (const id of ['market', 'board']) $(id).classList.toggle('stale', !status?.online);  // old numbers
  $('boardNote').textContent = status?.simulated ? 'Simulated on a PC, so it has no numbers of its own.' : 'An ESP32-S3 decides every trade.';
  showForm();
}
$('stateButton').onclick = connect;

function showForm() {
  const { side, kind, quantity, price } = readForm();
  const limit = kind === 'limit';
  input('quantity').setAttribute('aria-invalid', String(!quantity));
  input('limit').setAttribute('aria-invalid', String(limit && !price));
  $('priceField').classList.toggle('off', !limit);
  const verb = side === 'buy' ? 'Buy' : 'Sell';
  const button = /** @type {HTMLButtonElement} */ ($('submit'));
  button.classList.toggle('selling', side === 'sell');
  button.disabled = !canTrade() || Boolean(pending) || !quantity || (limit && !price);
  button.textContent = pending ? 'Asking the chip' : limit && price ? `${verb} ${quantity ?? ''} at ${price} or better` : `${verb} ${quantity ?? ''} now`;

  const other = best(side === 'buy' ? 'sell' : 'buy');
  let text = '';
  if (!quantity) text = 'Shares must be a whole number from 1 to 1,000.';
  else if (limit && !price) text = 'The price must be a whole number from 1 to 1,023.';
  else if (!me.account) text = '';
  else if (!limit && !other) text = 'Nobody is on the other side right now.';
  else if (side === 'buy') {
    // An order for "now" may pay up to a tenth more than the best price, and that much is held.
    const most = quantity * (limit ? price : Math.min(1023, other + Math.floor(other / 10)));
    text = `${limit ? 'At' : `About ${number.format(other * quantity)}, at`} most ${number.format(most)} of your ${number.format(me.account.cash)} free cash`;
  } else {
    text = `${limit ? 'At least' : 'About'} ${number.format((limit ? price : other) * quantity)} for ${quantity} of your ${number.format(me.account.shares)} free shares`;
  }
  $('estimate').textContent = text;
}
$('form').addEventListener('input', event => {
  // Touching the price means wanting that price.
  if (/** @type {HTMLElement} */ (event.target).id === 'limit') choosePrice(null);
  showForm();
});
$('form').addEventListener('change', () => {
  if (chosen('kind') === 'limit' && !input('limit').value) input('limit').value = String(best(chosen('side') === 'buy' ? 'buy' : 'sell') ?? 100);
  showForm();
});
$('form').addEventListener('click', event => {
  const step = /** @type {HTMLElement} */ (event.target).dataset?.step;
  if (!step) return;
  const [id, change] = step.split(' ');
  const max = id === 'limit' ? 1023 : 1000;
  const from = whole(id, max) ?? (id === 'limit' ? best('buy') ?? 100 : 1);
  const value = Math.min(max, Math.max(1, from + Number(change)));
  if (id === 'limit') choosePrice(value);
  else input(id).value = String(value);
  showForm();
});
/** Switches to "My price", and fills in a price unless it is null. */
function choosePrice(price) {
  /** @type {HTMLInputElement} */ (document.querySelector('input[value=limit]')).checked = true;
  if (price !== null) input('limit').value = String(price);
}

// The rungs are made once and then only change their text, so focus stays where it is.
const rungs = { sell: [], buy: [] };
for (const side of ['sell', 'buy']) {
  for (let i = 0; i < LEVELS; ++i) {
    const button = /** @type {HTMLButtonElement} */ (make('button', '', 'rung'));
    button.type = 'button';
    const bar = make('i'), price = make('b'), mine = make('span', '', 'mine'), count = make('span', '', 'count');
    button.append(bar, price, mine, count);
    button.onclick = () => { choosePrice(Number(price.textContent)); showForm(); };
    rungs[side].push({ button, bar, price, mine, count });
    $(side === 'sell' ? 'sells' : 'buys').append(button);
  }
}
rungs.sell.reverse();  // the cheapest offer stands lowest, next to the best bid

function showLadder() {
  const mine = new Map();
  for (const { side, price, remaining } of me.account?.orders ?? []) mine.set(`${side} ${price}`, (mine.get(`${side} ${price}`) ?? 0) + remaining);
  const shown = { sell: [...market.sell].sort((a, b) => a[0] - b[0]), buy: [...market.buy].sort((a, b) => b[0] - a[0]) };
  const most = Math.max(1, ...shown.sell.slice(0, LEVELS).map(l => l[1]), ...shown.buy.slice(0, LEVELS).map(l => l[1]));
  for (const side of ['sell', 'buy']) {
    rungs[side].forEach((rung, i) => {
      const [price, quantity] = shown[side][i] ?? [0, 0];
      const own = mine.get(`${side} ${price}`);
      rung.price.textContent = price ? String(price) : '';
      rung.count.textContent = quantity ? number.format(quantity) : '';
      rung.mine.textContent = own ? `yours ${own}` : '';
      rung.bar.style.transform = `scaleX(${quantity / most})`;
      rung.button.disabled = !price;
      rung.button.setAttribute('aria-label', price ? `${quantity} ${side === 'sell' ? 'for sale' : 'wanted'} at ${price}${own ? `, ${own} of them yours` : ''}. Use this price.` : 'Empty');
    });
  }
  const bid = best('buy'), ask = best('sell');
  $('gap').textContent = bid && ask ? `Sell now at ${bid}, buy now at ${ask}` : bid ? `Sell now at ${bid}, nothing for sale` : ask ? `Buy now at ${ask}, nobody buying` : 'Nobody is trading yet';
  showForm();
}

function showTrades() {
  const { trades } = market;
  const latest = trades.at(-1);
  $('price').textContent = latest ? String(latest.price) : '\u2013';
  document.title = latest ? `${latest.price} CHIP, exchange on chip` : 'Exchange on chip';
  $('noTrades').hidden = trades.length > 0;
  $('trades').replaceChildren(...trades.slice(-TAPE_TRADES).reverse().map(trade => {
    const row = make('li');
    const buys = trade.side === 'buy';
    const who = name => make('span', name === me.name ? 'you' : name, name === me.name ? 'you' : '');
    const text = make('span');
    text.append(who(buys ? trade.buyer : trade.seller), buys ? ' bought ' : ' sold ', String(trade.quantity), buys ? ' from ' : ' to ', who(buys ? trade.seller : trade.buyer));
    row.append(make('b', String(trade.price), trade.side), text);
    return row;
  }));
  drawLine();
}

/** The price of each trade in a row. Trades carry no time, so the steps are trades, not seconds. */
function drawLine(at = -1) {
  const svg = $('line');
  const prices = market.trades.map(trade => trade.price);
  svg.replaceChildren();
  $('priceNote').textContent = 'last trade';
  if (prices.length < 2) return svg.setAttribute('aria-label', 'Not enough trades for a line yet');
  const width = svg.clientWidth - 34, height = svg.clientHeight;
  const low = Math.min(...prices), high = Math.max(...prices);
  const x = i => i / (prices.length - 1) * width;
  const y = price => high === low ? height / 2 : 6 + (high - price) / (high - low) * (height - 12);
  const draw = (name, attributes, text = '') => {
    const element = document.createElementNS('http://www.w3.org/2000/svg', name);
    for (const key in attributes) element.setAttribute(key, attributes[key]);
    element.textContent = text;
    svg.append(element);
  };
  let path = `M0 ${y(prices[0])}`;
  prices.forEach((price, i) => { if (i) path += `H${x(i)}V${y(price)}`; });
  if (at >= 0) draw('path', { class: 'hair', d: `M${x(at)} 0V${height}` });
  draw('path', { d: path });
  const point = at >= 0 ? at : prices.length - 1;
  draw('circle', { cx: x(point), cy: y(prices[point]), r: 3.5 });
  draw('text', { x: width + 34, y: y(high) + 4, 'text-anchor': 'end' }, String(high));
  if (high !== low) draw('text', { x: width + 34, y: y(low) + 4, 'text-anchor': 'end' }, String(low));
  if (at >= 0) $('priceNote').textContent = at === prices.length - 1 ? 'last trade' : `${prices[at]}, ${prices.length - 1 - at} trades ago`;
  svg.setAttribute('aria-label', `Price of the last ${prices.length} trades: from ${prices[0]} to ${prices.at(-1)}, lowest ${low}, highest ${high}`);
}
$('line').addEventListener('pointermove', event => {
  const count = market.trades.length;
  if (count > 1) drawLine(Math.max(0, Math.min(count - 1, Math.round(event.offsetX / ($('line').clientWidth - 34) * (count - 1)))));
});
$('line').addEventListener('pointerleave', () => drawLine());

function showWorth() {
  const { account } = me;
  const price = market.trades.at(-1)?.price ?? 100;
  $('worth').textContent = account ? number.format(account.cash + account.cash_reserved + (account.shares + account.shares_reserved) * price) : '\u2013';
}

/** The rows of the order list by order number. They stay, so the keyboard focus stays too. */
const rows = new Map();

function showAccount() {
  const { account } = me;
  if (me.name) $('name').replaceChildren('You are ', make('b', me.name), remembered && !me.spectator ? '. This browser remembers you.' : '.');
  $('cash').textContent = account ? number.format(account.cash) : '\u2013';
  $('shares').textContent = account ? number.format(account.shares) : '\u2013';
  $('held').textContent = !account ? '\u2013' : [account.cash_reserved && number.format(account.cash_reserved), account.shares_reserved && `${account.shares_reserved} shares`].filter(Boolean).join(' + ') || '0';
  showWorth();

  /** @type {WaitingOrder[]} */ const orders = account?.orders ?? [];
  $('noOrders').hidden = !account || orders.length > 0;
  const cancelling = new Set(cancels.values());
  for (const { order, side, price, remaining } of orders) {
    if (!rows.has(order)) {
      const row = make('li'), text = make('span'), button = /** @type {HTMLButtonElement} */ (make('button'));
      button.type = 'button';
      button.onclick = () => { if (![...cancels.values()].includes(order)) cancel(order); };
      row.append(text, button);
      rows.set(order, { row, text, button });
      $('orders').append(row);
    }
    const { text, button } = rows.get(order);
    text.replaceChildren(make('b', side === 'buy' ? 'Buy' : 'Sell', side), ` ${remaining} at ${price}`);
    button.textContent = cancelling.has(order) ? 'Cancelling' : 'Cancel';
    button.setAttribute('aria-disabled', String(cancelling.has(order)));
    button.setAttribute('aria-label', `${button.textContent}: ${side} ${remaining} at ${price}`);
  }
  const left = new Set(orders.map(o => o.order));
  for (const [order, { row }] of rows) {
    if (left.has(order)) continue;
    const hadFocus = row.contains(document.activeElement);
    row.remove();
    rows.delete(order);
    if (hadFocus) (/** @type {HTMLElement|null} */ (document.querySelector('#orders button')) ?? $('ordersTitle')).focus();
  }
}

function showLeaders(leaders) {
  $('leaders').replaceChildren(...leaders.map(({ name, bot, worth }) => {
    const row = make('li');
    const mine = name === me.name;
    row.append(make('span', mine ? `${name} (you)` : name, mine ? 'you' : ''));
    if (bot) row.append(make('small', 'bot'));
    row.append(make('span', number.format(worth)));
    return row;
  }));
}

function showChip(stats) {
  const micro = ns => `${(ns / 1000).toFixed(1)} \u00b5s`;
  const hours = Math.floor(stats.uptime_s / 3600), minutes = Math.floor(stats.uptime_s / 60) % 60;
  $('p50').textContent = micro(stats.p50_ns);
  $('p99').textContent = micro(stats.p99_ns);
  $('heat').textContent = `${stats.celsius.toFixed(1)} \u00b0C`;
  $('ram').textContent = `${Math.round(stats.free_ram / 1000)} KB`;
  $('uptime').textContent = hours ? `${hours} h ${minutes} min` : minutes ? `${minutes} min` : `${stats.uptime_s} s`;
  $('boardNote').textContent = `An ESP32-S3 decides every trade. ${number.format(stats.commands)} commands so far.`;
}

// ---------------------------------------------------------------------------------------------
// The dot picture of the board. Each trade lights its lamp and sends out one ripple, at about the
// same moment as the lamp on the real board.
// ---------------------------------------------------------------------------------------------

const WIDE = 80, HIGH = 60, LAMP = [51.7, 27.1], CORE = [31, 30];
const RIPPLE_MS = 1100, LAMP_MS = 350;
/** @type {{side:string, start:number}[]} */ let ripples = [];
let animating = false;

const dots = (() => {
  const canvas = document.createElement('canvas');
  canvas.width = WIDE;
  canvas.height = HIGH;
  const g = /** @type {CanvasRenderingContext2D} */ (canvas.getContext('2d', { willReadFrequently: true }));
  const box = (light, x, y, w, h) => { g.fillStyle = `rgb(${light},${light},${light})`; g.fillRect(x, y, w, h); };
  g.translate(WIDE / 2, HIGH / 2);
  g.rotate(-0.16);
  g.translate(-WIDE / 2, -HIGH / 2);
  box(70, 5, 13, 70, 34);                                                                        // board
  for (let i = 0; i < 16; ++i) { box(215, 9 + i * 4, 15, 2, 2); box(215, 9 + i * 4, 43, 2, 2); }  // pins
  for (const [x, y, w, h] of [[8, 20, 1.6, 20], [8, 20, 4, 1.6], [11, 20, 1.6, 18], [11, 37, 4, 1.6], [14, 20, 1.6, 18]]) box(230, x, y, w, h);  // antenna
  box(200, 18, 19, 27, 22);                                                                      // lid
  box(120, 24, 27, 15, 1.6); box(120, 24, 31, 10, 1.6);
  box(150, 50, 27, 4, 4);                                                                        // lamp
  box(190, 58, 20, 5, 4); box(190, 58, 36, 5, 4);                                                // buttons
  box(225, 68, 18, 9, 7); box(225, 68, 34, 9, 7);                                                // USB
  const { data } = g.getImageData(0, 0, WIDE, HIGH);
  const found = [];
  for (let i = 0; i < WIDE * HIGH; ++i) {
    const light = data[i * 4] / 255 * data[i * 4 + 3] / 255;
    const x = i % WIDE, y = Math.floor(i / WIDE);
    if (light >= 0.03) found.push({ x, y, light, far: Math.hypot(x - CORE[0], y - CORE[1]), lamp: Math.hypot(x - LAMP[0], y - LAMP[1]) < 3.4 });
  }
  return found;
})();

function drawBoard(now = performance.now()) {
  const canvas = /** @type {HTMLCanvasElement} */ (document.getElementById('chip'));
  const width = canvas.clientWidth, scale = width / WIDE, density = Math.min(2, devicePixelRatio || 1);
  if (!width) return;
  canvas.width = Math.round(width * density);
  canvas.height = Math.round(scale * HIGH * density);
  const g = /** @type {CanvasRenderingContext2D} */ (canvas.getContext('2d'));
  g.scale(density, density);
  const style = getComputedStyle(document.documentElement);
  const colour = { fg: style.getPropertyValue('--fg'), buy: style.getPropertyValue('--green'), sell: style.getPropertyValue('--red') };
  const lit = ripples.findLast(r => now - r.start < LAMP_MS);
  for (const dot of dots) {
    let push = 0, side = '';
    for (const ripple of ripples) {
      const age = (now - ripple.start) / RIPPLE_MS;
      const strength = (1 - Math.abs(dot.far - age * 48) / 4) * (1 - age);
      if (!calm.matches && strength > push) { push = strength; side = ripple.side; }
    }
    if (dot.lamp && lit) { push = 1; side = lit.side; }
    const size = scale * Math.min(1, 0.22 + dot.light * 0.62 + push * 0.5);
    g.globalAlpha = Math.min(1, 0.3 + dot.light * 0.7 + push);
    g.fillStyle = push > 0.12 ? colour[side] : colour.fg;
    g.fillRect((dot.x + 0.5) * scale - size / 2, (dot.y + 0.5) * scale - size / 2, size, size);
  }
}

function flash(side) {
  if (document.hidden) return;
  ripples.push({ side, start: performance.now() });
  ripples.splice(0, ripples.length - 4);
  if (animating) return;
  animating = true;
  const frame = now => {
    ripples = ripples.filter(ripple => now - ripple.start < RIPPLE_MS);
    drawBoard(now);
    if (ripples.length) requestAnimationFrame(frame);
    else animating = false;
  };
  requestAnimationFrame(frame);
}

addEventListener('themechange', () => drawBoard());
addEventListener('resize', () => { drawBoard(); drawLine(); });

// How many people starred the project. Asked once an hour at most, because GitHub limits it. While
// there are none, or GitHub does not answer, the button just says "Star".
(async () => {
  const hour = 3600e3;
  let saved = null;
  try { saved = JSON.parse(localStorage.getItem('stars') ?? 'null'); } catch { /* storage is off */ }
  if (!saved || !(Date.now() - saved.at < hour)) {
    try {
      const answer = await fetch('https://api.github.com/repos/DrunkTrader/exchange-on-chip');
      if (answer.ok) saved = { at: Date.now(), count: Number((await answer.json()).stargazers_count) };
      localStorage.setItem('stars', JSON.stringify(saved));
    } catch { /* offline, or storage is off */ }
  }
  if (!(saved?.count > 0)) return;
  $('stars').textContent = new Intl.NumberFormat('en-US', { notation: 'compact', maximumFractionDigits: 1 }).format(saved.count).toLowerCase();
  $('github').setAttribute('aria-label', `Star this project on GitHub, it has ${number.format(saved.count)} so far`);
})();

showLadder();
drawBoard();
connect();
