// Saving values from the web page on a computer, against a mocked board that loses requests, refuses values
// and goes away. node tools/web_write_test.js
const { chromium } = require('playwright');
const path = require('path');
const ROOT = path.resolve(__dirname, '..');
let fails = 0; const ok = (c, m) => { if (!c) { console.log('FAIL', m); fails++ } else console.log('ok  ', m) };
const F = (i, g, n, u, d, v) => ({ i, g, n, u, d, v, o: v, r: Math.round(v * 10 ** d), ro: Math.round(v * 10 ** d), st: 1, mn: 0, mx: 2000 });
(async () => {
  const b = await chromium.launch(process.env.CHROME ? { executablePath: process.env.CHROME } : {});
  async function board(name, opt, run) {
    console.log('-- ' + name);
    const S = { drop: opt.drop || (() => false), rpm: 0, writes: 0, sent: [], dead: false,
      p: { have: true, busy: false, stage: 0, try: 1, when: '10:00', sum: 1, msg: '', kind: 0, linked: true, lastBackup: 3,
        fields: [F(0, 'Battery', 'Overvoltage', 'V', 1, 84), F(1, 'Battery', 'Undervoltage', 'V', 1, 58), F(4, 'Battery', 'Busbar current', 'A', 0, 120), F(5, 'Battery', 'Phase current', 'A', 0, 380), F(14, '3-Speed', 'Mid speed', '%', 0, 70)] } };
    const ctx = await b.newContext({ viewport: { width: 1440, height: 900 } }), p = await ctx.newPage();
    p.on('pageerror', e => { console.log('PAGE ERROR', e.message); fails++ });
    const live = () => ({ linked: true, speedOk: true, kmh: 0, rpm: S.rpm, volt: 78, amp: 0, kw: 0, soc: 80, tc: 30, tm: 30, gear: 'L', status: 'IDLE', faults: 0, fault: 'None', hz: 10, baud: 9600, gps: { seen: false }, trip: { km: 1 }, odo: 10, fw: 'x', maxKmh: 120, maxAmp: 200, drag: { state: 'IDLE', n: 4, target: 1, sp: [], haveBest: false } });
    function write() {
      S.writes++; S.p.busy = true; S.p.stage = 1; S.p.try = 1; S.p.msg = 'Writing...'; S.p.kind = 0;
      setTimeout(() => S.p.stage = 2, 500); setTimeout(() => S.p.stage = 3, 1000);
      setTimeout(() => { let bad = 0; for (const f of S.p.fields) { const w = opt.limit && f.i in opt.limit ? Math.min(f.r, opt.limit[f.i]) : f.r; if (w !== f.r) bad++; f.ro = w; f.o = w / 10 ** f.d }
        Object.assign(S.p, { busy: false, stage: 0, kind: bad ? 2 : 1, msg: bad ? 'Read-back differs: not all values accepted' : 'Written and verified OK' }) }, 1500);
    }
    await p.route('**/*', r => {
      const u = new URL(r.request().url()), q = Object.fromEntries(u.searchParams), json = o => r.fulfill({ contentType: 'application/json', body: JSON.stringify(o) });
      if (u.pathname === '/') return r.fulfill({ path: path.join(ROOT, 'assets/web/index.html') });
      if (u.port === '81') return r.abort();
      const lost = S.dead ? 'before' : S.drop(u.pathname, q, S);
      if (lost === 'before') return r.abort();
      let out = {};
      if (u.pathname === '/api/live') out = live();
      else if (u.pathname === '/api/params') out = S.p;
      else if (u.pathname === '/api/params/read') out = S.p;
      else if (u.pathname === '/api/params/set') { const f = S.p.fields.find(x => x.i == q.i); f.r = +q.raw; f.v = f.r / 10 ** f.d; S.sent.push(q.i + ':' + q.raw); out = S.p }
      else if (u.pathname === '/api/params/undo') { S.p.fields.forEach(f => { f.r = f.ro; f.v = f.o }); out = S.p }
      else if (u.pathname === '/api/params/write') { if (!S.p.busy) write(); out = S.p }
      else if (u.pathname === '/api/settings') out = { advanced: 0, kmhAt1000: 100 };
      else if (u.pathname === '/api/profile') out = { p: [{ have: false, v: [] }, { have: false, v: [] }], names: [], now: [], have: false };
      else if (u.pathname === '/api/lists') out = { trips: [], faults: [], runs: [], backups: [], graph: { kmh: [], amp: [] } };
      else if (u.pathname === '/api/runs') out = [];
      if (lost === 'after') return r.abort();
      return json(out);
    });
    await p.goto('http://votol.local/'); await p.waitForTimeout(400);
    await p.click('nav button[data-t="tune"]'); await p.waitForSelector('.prow');
    await run(p, S); await ctx.close();
  }
  const type = async (p, i, v) => { const x = p.locator(`.pin[data-i="${i}"]`); await x.click(); await x.press('Control+a'); await p.keyboard.type(v, { delay: 30 }) };
  const head = p => p.locator('#mHead').innerText();
  await board('type, then click save at once', {}, async (p, S) => {
    await type(p, 4, '135'); await p.click('#pWrite', { timeout: 2000 }); await p.waitForTimeout(300);
    ok((await head(p)).includes('1'), 'the confirm box opens on the first click'); ok((await p.locator('#mBody').innerText()).includes('135'), 'and shows 135');
    ok(S.p.fields[2].r === 135, 'the board already has 135');
    await p.click('#mGo'); await p.waitForTimeout(700); ok(await p.locator('.steps li.do').count() === 1, 'steps are visible while saving');
    await p.waitForTimeout(1800); ok((await head(p)).includes('บันทึกแล้ว'), 'result: ' + await head(p)); ok(await p.locator('.steps li.ok').count() === 4, 'all four steps ticked');
    await p.click('#mGo'); ok(await p.locator('#sBar').isHidden(), 'nothing left to save'); });
  await board('lost: set twice, write answer, two status requests', { drop: (() => { const n = {}; return (u, q) => { n[u] = (n[u] || 0) + 1; if (u === '/api/params/set' && n[u] <= 2) return 'before'; if (u === '/api/params/write' && n[u] === 1) return 'after'; if (u === '/api/params' && n[u] >= 3 && n[u] <= 4) return 'before' } })() }, async (p, S) => {
    await type(p, 5, '420'); await p.click('#pWrite'); await p.waitForSelector('#modal', { state: 'visible' }); await p.waitForTimeout(200); await p.click('#mGo'); await p.waitForTimeout(5500);
    ok((await head(p)).includes('บันทึกแล้ว'), 'still saved: ' + await head(p)); ok(S.writes === 1, 'written once (' + S.writes + ')'); });
  await board('write request never arrives', { drop: u => u === '/api/params/write' && 'before' }, async (p, S) => {
    await type(p, 5, '420'); await p.click('#pWrite'); await p.waitForTimeout(300); await p.click('#mGo'); await p.waitForTimeout(3000);
    ok((await head(p)) === 'ยังไม่ได้บันทึก' && S.writes === 0, 'says so: ' + (await p.locator('#mBody').innerText()).split('\n').pop()); ok(await p.locator('.prow.chg').count() === 1, 'the value is still in the editor'); });
  await board('controller limits one of two values', { limit: { 5: 400 } }, async (p, S) => {
    await type(p, 5, '450'); await type(p, 4, '130'); await p.click('#pWrite'); await p.waitForTimeout(300); await p.click('#mGo'); await p.waitForTimeout(2600);
    const tx = await p.locator('#mBody').innerText(); ok((await head(p)) === 'มีบางค่าที่กล่องไม่รับ' && tx.includes('แรงบิดมอเตอร์') && tx.includes('450') && tx.includes('400') && !tx.includes('กระแสสูงสุดจากแบต'), 'names only the refused value');
    if (process.env.SHOT) await p.screenshot({ path: process.env.SHOT });
    await p.click('#mNo'); await p.waitForTimeout(400); ok(await p.locator('.prow.chg').count() === 0, 'use controller values clears it'); });
  await board('typing is not disturbed, wheels turning blocks saving', {}, async (p, S) => {
    const x = p.locator('.pin[data-i="0"]'); await x.click(); await x.press('Control+a'); await p.keyboard.type('8'); await p.waitForTimeout(900); await p.keyboard.type('8.5'); await p.waitForTimeout(600);
    ok(await x.inputValue() === '88.5' && S.p.fields[0].r === 885, 'slow typing keeps the text: ' + await x.inputValue());
    S.rpm = 200; await p.waitForTimeout(1300); await p.click('#pWrite'); await p.waitForTimeout(300); ok(await p.locator('#mGo').isDisabled(), 'save is locked while the wheel turns');
    S.rpm = 0; await p.waitForTimeout(1300); ok(await p.locator('#mGo').isEnabled(), 'and opens when it stops'); });
  await board('board goes away and comes back', {}, async (p, S) => {
    S.dead = true; await p.waitForTimeout(5600); ok(await p.locator('#netBox').isVisible() && (await p.locator('#pill').innerText()).includes('ไม่ตอบ'), 'the page says the board does not answer');
    S.dead = false; await p.waitForTimeout(1600); ok(await p.locator('#netBox').isHidden() && (await p.locator('#pill').innerText()).includes('ต่อกับกล่องแล้ว'), 'back by itself, no refresh');
    const btn = p.locator('.prow button[data-b="4"][data-d="1"]'); await btn.hover(); await p.mouse.down(); await p.waitForTimeout(1000); await p.mouse.up(); await p.waitForTimeout(500);
    ok(S.p.fields[2].r > 123, 'holding + keeps counting: ' + S.p.fields[2].r); await p.click('#pUndo'); await p.waitForTimeout(400); ok(await p.locator('.prow.chg').count() === 0 && S.p.fields[2].r === 120, 'cancel puts it back'); });
  await b.close(); console.log(fails ? fails + ' FAILED' : 'web_write_test: all passed'); process.exit(fails ? 1 : 0);
})();
