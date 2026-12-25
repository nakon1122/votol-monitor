// Clicks through the new 1.9.3 web functions against a mocked board and checks the requests:
// delete one trip / all trips, delete one fault row / clear the log, typed tune value, save + open a parameter file.
// node tools/web_func_test.js
const { chromium } = require('playwright');
const path = require('path'), fs = require('fs');
const ROOT = path.resolve(__dirname, '..');
let fails = 0; const ok = (c, m) => { if (!c) { console.log('FAIL', m); fails++ } else console.log('ok  ', m) };
const live = { linked: true, speedOk: true, kmh: 0, rpm: 0, volt: 78, amp: 0, kw: 0, soc: 80, tc: 30, tm: 30, gear: 'L', status: 'IDLE', faults: 0, fault: 'None', hz: 10, baud: 9600,
  gps: { seen: false }, trip: { km: 1, max: 1, avg: 1, maxA: 1, wh: 1, whkm: 1 }, odo: 10, fw: 'VOTOL Monitor 1.9.4', maxKmh: 120, maxAmp: 200,
  drag: { state: 'IDLE', n: 4, target: 1, sp: [], haveBest: false } };
let trips = [3, 2, 1].map(id => ({ id, when: '0' + id + ' Dec 10:00', km: id, max: 50, avg: 30, maxA: 100, wh: 40, whkm: 40, secs: 600 }));
let faults = [{ t: '2026-12-01 10:01:09', e: 'CLEAR', trip: 1, name: 'None', kmh: 1, amp: 1, volt: 70 }, { t: '2026-12-01 10:01:02', e: 'SET', trip: 1, name: 'Overcurrent', kmh: 30, amp: 200, volt: 70 }];
const F = (i, g, n, u, d, v) => ({ i, g, n, u, d, v, o: v, r: Math.round(v * 10 ** d), ro: Math.round(v * 10 ** d), st: 1, mn: 0, mx: 9999 });
let params = { have: true, busy: false, when: '10:00', sum: 0xABC, msg: '', kind: 0, linked: true, lastBackup: 1,
  fields: [F(0, 'Battery', 'Overvoltage', 'V', 1, 88), F(1, 'Battery', 'Undervoltage', 'V', 1, 60), F(37, 'Throttle', 'Start voltage', 'V', 2, 1.1), F(6, 'Sport', 'Sport current limit', 'A', 0, 200)] };
const reqs = []; let cloudCfg = false;
(async () => {
  const b = await chromium.launch();
  const ctx = await b.newContext({ viewport: { width: 390, height: 844 }, acceptDownloads: true });
  const p = await ctx.newPage();
  p.on('dialog', d => d.accept());
  p.on('pageerror', e => { console.log('PAGE ERROR', e.message); fails++ });
  await p.route('**/*', r => {
    const u = new URL(r.request().url()); const q = Object.fromEntries(u.searchParams);
    const json = o => r.fulfill({ contentType: 'application/json', body: JSON.stringify(o) });
    if (u.pathname.startsWith('/api/')) reqs.push(u.pathname + ' ' + JSON.stringify(q));
    if (u.pathname === '/') return r.fulfill({ path: path.join(ROOT, 'assets/web/index.html') });
    if (u.pathname === '/api/live') return json(live);
    if (u.pathname === '/api/trips') return json(trips);
    if (u.pathname === '/api/trip/del') { trips = q.all === 'yes' ? [] : trips.filter(x => x.id != q.id); return json(trips) }
    if (u.pathname === '/api/faultlog') return json(faults);
    if (u.pathname === '/api/fault/del') { faults = q.all === 'yes' ? [] : faults.filter(x => !(x.t === q.t && x.e === q.e)); return json(faults) }
    if (u.pathname === '/api/lists') return json({ trips: [], faults: [], runs: [], backups: [], graph: { kmh: [], amp: [] } });
    if (u.pathname === '/api/params') return json(params);
    if (u.pathname === '/api/params/set') { const f = params.fields.find(x => x.i == q.i); f.r = +q.raw; f.v = f.g == 'Throttle' ? Math.floor(f.r * 550 / 255 + 2.2) / 100 : f.r / 10 ** f.d; return json(params) }
    if (u.pathname === '/api/params/setmany') { q.s.split(',').forEach(it => { const [i, r] = it.split(':'); const f = params.fields.find(x => x.i == i); f.r = +r; f.v = f.r / 10 ** f.d }); return json(params) }
    if (u.pathname === '/api/profile') return json({ p: [{ have: false, v: [] }, { have: false, v: [] }], names: [], now: [], have: false });
    if (u.pathname === '/api/settings') return json({ advanced: 0, circMm: 1928, kmhAt1000: 115.7, dash: 0, speedSrc: 2, logRate: 0, dragTarget: 1, wifi: 1, rollout: 0, gpsRate: 0, maxG10: 16, cloudTune: 0 });
    if (u.pathname === '/api/files') return json([]);
    if (u.pathname === '/api/cloud/token') { cloudCfg = true; return json({ cloud: { configured: true, online: false, http: 0 }, ble: 'unsupported', bleLeft: 0, bleOn: false }) }
    if (u.pathname === '/api/cloud') return json({ cloud: { configured: cloudCfg, online: false, http: 0 }, ble: 'unsupported', bleLeft: 0, bleOn: false });
    if (u.pathname === '/api/runs') return json([
      {when:'09 Dec 02:16', n:4, done:true, why:'', rid:'696985', t:[2.2,5.4,8.1,12.6,0], v:[58,120,147,168,0], peakA:420},
      {when:'09 Dec 02:17', n:4, done:false, why:'brownout', rid:'650000', t:[2.1,0,0,0,0], v:[60,0,0,0,0], peakA:410},
      {when:'09 Dec 00:43', n:4, done:false, why:'', rid:'303015', t:[2.3,5.7,10.4,0,0], v:[56,91,69,0,0], peakA:387}]);
    return json({});
  });
  await p.goto('http://votol.local/');
  await p.waitForTimeout(500);
  // ---- drag history: a run cut by a board restart says so (v1.9.8)
  await p.click('nav button[data-t="drag"]').catch(() => {}); await p.waitForTimeout(400);
  { const tx = await p.locator('#runs').innerText().catch(() => '');
    ok(tx.includes('บอร์ดรีสตาร์ตระหว่างวิ่ง') && tx.includes('ไฟตก'), 'restart row shows the reason (ไฟตก)');
    ok(tx.includes('หยุดก่อน'), 'stopped row still says stopped'); }
  // ---- log tab
  await p.click('nav button[data-t="log"]'); await p.waitForTimeout(500);
  ok(await p.locator('#trips tr').count() === 3, 'trip list shows 3 trips');
  await p.locator('#trips tr').nth(1).locator('button.xb').click(); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/trip/del {"id":"2"}'), 'delete trip #2 sends id=2');
  ok(await p.locator('#trips tr').count() === 2 && !(await p.locator('#trips').innerText()).includes('02 Dec'), 'trip #2 gone from the list');
  await p.click('button[onclick="tripDel(0)"]'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/trip/del {"all":"yes"}'), 'delete all trips sends all=yes');
  ok((await p.locator('#trips').innerText()).includes('ยังไม่มีทริป'), 'empty trip list message');
  ok(await p.locator('#faults tr').count() === 2, 'fault log shows 2 rows');
  await p.locator('#faults tr').nth(1).locator('button.xb').click(); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/fault/del {"t":"2026-12-01 10:01:02","e":"SET"}'), 'delete fault row sends its time + event');
  ok(await p.locator('#faults tr').count() === 1, 'one fault row left');
  await p.click('button[onclick="faultDel(-1)"]'); await p.waitForTimeout(300);
  ok(reqs.some(x => x === '/api/fault/del {"all":"yes"}'), 'clear log sends all=yes');
  ok((await p.locator('#faults').innerText()).includes('ไม่มี'), 'empty fault log message');
  // ---- tune tab
  await p.click('nav button[data-t="tune"]'); await p.waitForTimeout(500);
  ok(await p.locator('.ptabs button').count() === 6, 'tabs: often, Battery, Sport, Throttle, launch, backups');
  await p.click('.ptabs button[data-g="Battery"]');
  const inp = p.locator('.prow input.pin').first();
  await inp.fill('90.5'); await inp.press('Enter'); await inp.blur(); await p.waitForTimeout(500);
  ok(reqs.some(x => x === '/api/params/set {"i":"0","raw":"905"}'), 'typed 90.5 V -> raw 905');
  ok(await p.locator('.prow.chg').count() === 1 && (await p.locator('#sHead').innerText()).includes('1'), 'changed row marked, bar says 1');
  ok(await p.locator('.ptabs button.on i').innerText() === '1', 'tab badge counts the change');
  await p.click('.ptabs button:has-text("คันเร่ง")'); await p.waitForTimeout(300);
  const ti = p.locator('.prow input.pin').first();
  await ti.fill('1.25'); await ti.blur(); await p.waitForTimeout(500);
  const tr = reqs.filter(x => x.startsWith('/api/params/set {"i":"37"')).pop();
  const raw = tr && +JSON.parse(tr.slice(16)).raw;
  ok(raw && Math.abs(Math.floor(raw * 550 / 255 + 2.2) / 100 - 1.25) < 0.006, 'throttle 1.25 V -> raw ' + raw);
  const [dl] = await Promise.all([p.waitForEvent('download'), p.click('button[onclick="pSave()"]')]);
  const file = '/tmp/votol_params_test.json'; await dl.saveAs(file);
  const d = JSON.parse(fs.readFileSync(file, 'utf8'));
  ok(d.votol === 'params' && d.fields.length === 4 && d.fields.find(x => x.i == 0).r === 905, 'saved file holds the editor values (' + dl.suggestedFilename() + ')');
  d.fields.find(x => x.i == 6).r = 180; fs.writeFileSync(file, JSON.stringify(d));
  await p.setInputFiles('#pFile', file); await p.waitForTimeout(500);
  const sm = reqs.find(x => x.startsWith('/api/params/setmany'));
  ok(sm && sm.includes('6:180') && sm.includes('0:905'), 'open file sends every value: ' + sm);
  await p.setInputFiles('#pFile', { name: 'x.json', mimeType: 'application/json', buffer: Buffer.from('{"a":1}') }); await p.waitForTimeout(300);
  ok(reqs.filter(x => x.startsWith('/api/params/setmany')).length === 1, 'a wrong file is refused (nothing sent)');
  await p.click('nav button[data-t="dash"]'); await p.waitForTimeout(300);
  ok((await p.locator('#gArc').getAttribute('style') || '').includes('stroke-dasharray: 0'), 'gauge at 0 km/h');
  // ---- board without Bluetooth (CYD): the module code is pasted on the page, or comes with the link of the cloud page (v2.0.0)
  { const code = 'ab12'.repeat(16);
    await p.click('nav button[data-t="setup"]'); await p.waitForTimeout(400);
    ok(await p.locator('#cTok').isVisible() && !(await p.locator('#bRow').isVisible()), 'code box shown on a board without Bluetooth');
    await p.fill('#cCode', 'CLOUD_TOKEN 1234'); await p.click('#cTok button'); await p.waitForTimeout(200);
    ok((await p.locator('#cTokMsg').innerText()).includes('รหัสไม่ถูกต้อง') && !reqs.some(x => x.startsWith('/api/cloud/token')), 'a wrong code is not sent');
    await p.fill('#cCode', 'CLOUD_TOKEN ' + code + ' '); await p.click('#cTok button'); await p.waitForTimeout(300);
    ok(reqs.some(x => x === '/api/cloud/token {"t":"' + code + '"}') && (await p.locator('#cTokMsg').innerText()).includes('บันทึกรหัสแล้ว'), 'code saved');
    reqs.length = 0; cloudCfg = false; await p.goto('about:blank'); await p.goto('http://votol.local/#token=' + code); await p.waitForTimeout(1200);
    ok(reqs.some(x => x === '/api/cloud/token {"t":"' + code + '"}') && !p.url().includes(code), 'link from the cloud page saves the code and removes it from the address'); }
  await b.close();
  console.log(fails ? fails + ' FAILED' : 'web_func_test: all passed');
  process.exit(fails ? 1 : 0);
})();
