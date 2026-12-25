// CAN tab of the wscan board against a mocked board: renders the id table, sends rate / mark / clear / ACK.
// node tools/web_can_test.js   (screenshot -> assets/screens/wscan_web_can.png)
const { chromium } = require('playwright');
const path = require('path');
const ROOT = path.resolve(__dirname, '..');
let fails = 0; const ok = (c, m) => { if (!c) { console.log('FAIL', m); fails++ } else console.log('ok  ', m) };
const live = { linked: false, speedOk: false, kmh: 0, rpm: 0, volt: 0, amp: 0, kw: 0, soc: 0, tc: 0, tm: 0, gear: 'L', status: 'IDLE', faults: 0, fault: 'None', hz: 0, baud: 9600,
  gps: { seen: false }, trip: { km: 0 }, odo: 0, fw: 'VOTOL Monitor 1.9.7 CAN', maxKmh: 120, maxAmp: 200, drag: { state: 'IDLE', n: 4, target: 1, sp: [] },
  can: { rate: 250, locked: true, state: 'listening', frames: 18342, ids: 6 } };
let can = { rate: 250, want: 0, locked: true, ack: false, state: 'listening', frames: 18342, kept: 18342, cap: 150000, busErr: 0, rxErr: 0, rounds: 0, dropped: 0, marks: 0, poll: true, live: true, replies: 5123, hz: 16.4, chk: '18 05D2 0020', params: true, bus: true, faults: true, stopped: false, thr: 40, ids: [
  { id: '18FF50E5', ext: 1, n: 9120, hz: 50.0, dlc: 8, d: '12 0B 7C 01 00 00 3A 00', ch: 0x06, ever: 0x47, age: 12 },
  { id: '18FF51E5', ext: 1, n: 4560, hz: 25.0, dlc: 8, d: '00 00 2D 31 00 00 00 00', ch: 0x00, ever: 0x0C, age: 30 },
  { id: '0A0', ext: 0, n: 912, hz: 5.0, dlc: 4, d: '01 00 FF 7F', ch: 0, ever: 0, age: 80 },
  { id: '18FEF100', ext: 1, n: 3750, hz: 20.0, dlc: 8, d: '00 00 00 00 00 00 00 00', ch: 0, ever: 0, age: 9000 }] };
const reqs = [];
(async () => {
  const b = await chromium.launch();
  const p = await (await b.newContext({ viewport: { width: 390, height: 844 }, deviceScaleFactor: 2 })).newPage();
  p.on('dialog', d => d.accept()); p.on('pageerror', e => { console.log('PAGE ERROR', e.message); fails++ });
  await p.route('**/*', r => {
    const u = new URL(r.request().url()); const q = Object.fromEntries(u.searchParams); const j = o => r.fulfill({ contentType: 'application/json', body: JSON.stringify(o) });
    if (u.pathname.startsWith('/api/')) reqs.push(u.pathname + ' ' + JSON.stringify(q));
    if (u.pathname === '/') return r.fulfill({ path: path.join(ROOT, 'assets/web/index.html') });
    if (u.pathname === '/api/live') return j(live);
    if (u.pathname === '/api/can') return j(can);
    if (u.pathname === '/api/can/set') { if (q.rate !== undefined) can.want = +q.rate; if (q.ack) can.ack = q.ack === '1'; if (q.clear) { can.ids = []; can.frames = 0 } if (q.mark) can.marks++; if (q.poll) can.poll = q.poll === '1'; return j(can) }
    if (u.pathname === '/api/runs') return j([]);
    return j({});
  });
  await p.goto('http://votol.local/'); await p.waitForTimeout(700);
  ok(await p.locator('#navCan').isVisible(), 'CAN tab appears on the CAN board');
  await p.click('#navCan'); await p.waitForTimeout(900);
  ok(await p.locator('#cIds tr').count() === 4, 'four ids listed');
  ok((await p.locator('#cIds tr').first().innerText()).startsWith('0A0'), 'standard ids first, then extended by number');
  ok((await p.locator('#cState').innerText()).includes('250 kbit/s'), 'state shows the bit rate');
  await p.screenshot({ path: path.join(ROOT, 'assets/screens/wscan_web_can.png'), fullPage: true });
  await p.click('#cRate button[data-r="500"]'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/can/set {"rate":"500"}'), 'rate 500k sent');
  await p.click('button[onclick="canMark(\'THROTTLE\')"]'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/can/set {"mark":"THROTTLE"}'), 'throttle marker sent');
  await p.fill('#cMark', 'pc read!'); await p.click('button[onclick="canMark($(\'cMark\').value)"]'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/can/set {"mark":"PCREAD"}'), 'own marker cleaned to PCREAD');
  ok((await p.locator('#cLive').innerText()).includes('16.4') && (await p.locator('#cLive').innerText()).includes('คันเร่ง 40'), 'live answers and throttle shown');
  await p.click('#cPoll'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/can/set {"poll":"0"}') && (await p.locator('#cLive').innerText()).includes('อ่านค่าตั้งจากกล่องแล้ว'), 'sending switched off');
  await p.click('#cAck'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/can/set {"ack":"1"}'), 'ACK switched on after the question (shown only while polling is off)');
  await p.click('button[onclick="canClear()"]'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/can/set {"clear":"yes"}') && await p.locator('#cIds tr').count() === 1, 'clear empties the table');
  ok(await p.locator('a[href="/can.csv"]').count() === 1, 'CSV download link');
  await b.close();
  console.log(fails ? fails + ' FAILED' : 'web_can_test: all passed'); process.exit(fails ? 1 : 0);
})();
