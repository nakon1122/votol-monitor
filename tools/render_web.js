// Screenshots of the web dashboard with a mocked board API (no hardware needed).
// node tools/render_web.js  -> assets/screens/web_*.png
const { chromium } = require('playwright');
const path = require('path');
const ROOT = path.resolve(__dirname, '..');
const sp = (t, v, a) => ({ done: t > 0, t, v, a });
const best = [sp(3.41, 38.6, 205), sp(7.97, 90.4, 214), sp(11.30, 128.2, 190), sp(16.52, 140.0, 170), sp(0)];
const live = (o = {}) => Object.assign({
  linked: true, speedOk: true, kmh: 62.4, rpm: 539, volt: 78.4, amp: 48.6, kw: 3.81, soc: 85, tc: 42, tm: 55, gear: 'H',
  status: 'RUN', faults: 0, fault: 'None', hz: 10.2, baud: 9600, src: 0,
  gps: { seen: true, fix: true, ubx: true, sats: 14, hz: 25, acc: 0.3 },
  trip: { km: 12.4, max: 98, avg: 37, maxA: 186, wh: 508, whkm: 41 }, odo: 1284, fw: 'VOTOL Monitor 1.9.4', sd: false,
  freeKB: 512, maxKmh: 120, maxAmp: 200, dash: 0,
  drag: { state: 'IDLE', el: 0, dist: 0, spd: 0, gps: false, wait: false, roll: false, n: 4, target: 1, bestN: 4, sp: [sp(0), sp(0), sp(0), sp(0), sp(0)].map(x => ({ ...x, v: 0, a: 0 })), peakA: 0, peakKw: 0, spin: false, spinCorr: false, maxSlip: 0, slipOk: false, slip: 0, hybrid: false, haveBest: true, best, bestWhen: '03 Nov 18:12' },
}, o);
const graph = { kmh: [], amp: [] };
for (let i = 0; i < 180; i++) { const t = i / 180; let k = 60 + 35 * Math.sin(t * 9) * (t < .5 ? t * 2 : 1) + (i > 150 ? -50 * (i - 150) / 30 : 0); graph.kmh.push(Math.max(0, k)); graph.amp.push(i > 150 ? -25 : 60 + 110 * Math.cos(t * 9 - .6) + (i % 7) * 4); }
const lists = {
  trips: [41, 40, 39, 38].map((id, i) => ({ id, when: ['03 Nov 17:40', '02 Nov 19:01', '02 Nov 08:12', '01 Nov 18:30'][i], km: [18.2, 22.7, 9.4, 31][i], max: 92 + i * 3, maxA: 170 + i * 6, whkm: 38 + i })),
  faults: [{ when: '18:31:07', set: true, name: 'Overcurrent', kmh: 64, amp: 205, volt: 74.2 }, { when: '18:31:09', set: false, name: 'None', kmh: 55, amp: 175, volt: 75.2 }, { when: '18:02:44', set: true, name: 'Hall fault', kmh: 46, amp: 145, volt: 76.2 }],
  runs: [],
  backups: [{ id: 4, when: '03 Nov 18:20', sum: 0xACB }, { id: 3, when: '01 Nov 09:12', sum: 0x1A684 }], graph,
};
const TRIPS = [44, 43, 42, 41, 40, 39].map((id, i) => ({ id, when: ['03 Dec 17:40', '03 Dec 08:05', '02 Dec 19:01', '02 Dec 12:30', '02 Dec 08:12', '01 Dec 18:30'][i], km: [18.2, 0, 22.7, 3.1, 9.4, 31][i], max: [92, 0, 98, 54, 77, 104][i], avg: [38, 0, 41, 26, 33, 45][i], maxA: 170 + i * 6, wh: 700, whkm: [38, 0, 41, 44, 39, 42][i], secs: [1720, 45, 1990, 430, 1010, 2480][i] }));
const FAULTLOG = [{ t: '2026-12-03 18:31:09', e: 'CLEAR', trip: 44, name: 'None', kmh: 55, amp: 175, volt: 75.2 }, { t: '2026-12-03 18:31:07', e: 'SET', trip: 44, name: 'Overcurrent', kmh: 64, amp: 205, volt: 74.2 }, { t: '2026-12-02 18:02:44', e: 'SET', trip: 42, name: 'Hall fault', kmh: 46, amp: 145, volt: 76.2 }];
const F = (i, g, n, u, d, v, o, st) => ({ i, g, n, u, d, v, o, r: Math.round(v * 10 ** d), ro: Math.round(o * 10 ** d), st, mn: 0, mx: 9999 });
const params = {
  have: true, busy: false, when: '18:20', sum: 0xACB, msg: 'Read OK', kind: 1, stopped: true, linked: true, lastBackup: 4, fields: [
    F(0, 'Battery', 'Overvoltage', 'V', 1, 90.5, 90, 1), F(1, 'Battery', 'Undervoltage', 'V', 1, 60, 60, 1), F(4, 'Battery', 'Busbar current', 'A', 0, 180, 180, 1), F(5, 'Battery', 'Phase current', 'A', 0, 450, 450, 1),
    F(6, 'Sport', 'Sport current limit', 'A', 0, 45, 30, 1), F(9, 'Sport', 'Speed ratio', '%', 0, 60, 40, 1), F(10, 'Sport', 'Soft-start grade', '', 0, 16, 16, 1),
    { ...F(26, 'Motor', 'Pole pairs', '', 0, 4, 4, 1), adv: true }, F(28, 'Motor', 'Reverse speed limit', '%', 0, 30, 30, 1)],
};
const settings = { dash: 0, speedSrc: 2, logRate: 0, cells: 20, cellEmptyMv: 3000, cellFullMv: 4150, maxKmh: 120, maxAmp: 200, backlight: 4, wifi: 1, tzHours: 7, rollout: 0, gpsRate: 1, tyreW: 130, tyreA: 70, tyreR: 17, wheelCorr: 0, ratioX100: 100, maxG10: 16, advanced: 0, cloudTune: 0, circMm: 1928, kmhAt1000: 115.7, headless: false };
let SET = settings;
settings.dragTarget = 1;
// trace of a run for /dl?f=/tr/<rid>.bin (20-byte records, as the board writes them)
function traceBin(rid, target, vmax, tau, amax) {
  const recs = []; let d = 0, v = 0, t = 0;
  while (d < target + 2 && t < 70) { t += 0.05; const vt = vmax * (1 - Math.exp(-t / tau)); v += (vt - v) * Math.min(1, t / 0.4); d += v / 3.6 * 0.05;
    const a = amax * Math.exp(-t / 10) + 55, thr = t < 0.6 ? t / 0.6 * 210 : (t > 2.1 && t < 2.5 ? 150 : 255);
    recs.push([rid + Math.round(t * 1000), d, v, a, v * 56.5, 84 - a * 0.035, thr]); }
  const b = Buffer.alloc(recs.length * 20);
  recs.forEach((r, i) => { const o = i * 20; b.writeUInt32LE(r[0] >>> 0, o); b.writeFloatLE(r[1], o + 4); b.writeUInt16LE(Math.round(r[2] * 10), o + 8);
    b.writeInt16LE(Math.round(r[3] * 10), o + 10); b.writeUInt16LE(Math.round(r[4]), o + 12); b.writeUInt16LE(Math.round(r[5] * 10), o + 14);
    b.writeUInt8(Math.round(r[6]), o + 16); b.writeUInt8(120, o + 17); b.writeUInt8(48, o + 18); });
  return b;
}
const TRACES = { '412000': [402.3, 142, 6.0, 330], '388000': [402.3, 138, 6.3, 320], '501000': [1000, 192, 9, 300] };
const RUNS = [
  { when: '13 Nov 06:12', n: 4, done: true, rid: '412000', t: [2.47, 5.97, 9.51, 14.18], v: [55.7, 103.3, 120.4, 132.0], peakA: 330 },
  { when: '13 Nov 06:02', n: 4, done: true, rid: '388000', t: [2.55, 6.11, 9.70, 14.41], v: [54.1, 101.0, 118.2, 129.5], peakA: 320 },
  { when: '11 Nov 19:42', n: 5, rid: '501000', done: true, t: [3.33, 7.78, 11.04, 15.62, 26.94], v: [39.6, 92.5, 131.2, 185.5, 190.0], peakA: 210 },
  { when: '11 Nov 19:30', n: 3, done: true, t: [3.36, 7.84, 11.12], v: [39.2, 92.0, 130.6], peakA: 206 },
  { when: '11 Nov 19:18', n: 4, done: false, t: [3.40, 7.95, 0, 0], v: [38.8, 90.1, 0, 0], peakA: 180 },
  { when: '03 Nov 18:31', n: 4, done: true, t: [3.33, 7.78, 11.04, 16.24], v: [39.6, 92.5, 131.2, 140], peakA: 210 },
  { when: '03 Nov 18:12', n: 4, done: true, t: [3.41, 7.97, 11.30, 16.52], v: [38.6, 90.4, 128.2, 140], peakA: 214 },
  { when: 'boot+812s', n: 3, done: true, t: [3.45, 8.01, 11.31], v: [38.4, 90.0, 128.0], peakA: 201 }];
lists.runs = RUNS.slice(0, 10);
async function shot(page, name, liveObj, setup) {
  await page.route('**/*', r => {
    const u = new URL(r.request().url());
    const json = b => r.fulfill({ contentType: 'application/json', body: JSON.stringify(b) });
    if (u.pathname === '/') return r.fulfill({ path: path.join(ROOT, 'assets/web/index.html') });
    if (u.pathname === '/api/live') return json(liveObj);
    if (u.port === '81' && u.pathname === '/live') return r.fulfill({ contentType: 'text/event-stream', headers: { 'Access-Control-Allow-Origin': '*' }, body: 'retry: 60000\n\ndata: ' + JSON.stringify(liveObj) + '\n\n' });
    if (u.pathname === '/api/runs') return json(RUNS);
    if (u.pathname === '/dl' && /^\/tr\/\d+\.bin$/.test(u.searchParams.get('f') || '')) { const id = u.searchParams.get('f').slice(4, -4), T = TRACES[id];
      return T ? r.fulfill({ contentType: 'application/octet-stream', body: traceBin(+id, ...T) }) : r.fulfill({ status: 404, body: 'not found' }); }
    if (u.pathname === '/api/lists') return json(lists);
    if (u.pathname === '/api/trips' || u.pathname === '/api/trip/del') return json(TRIPS);
    if (u.pathname === '/api/faultlog' || u.pathname === '/api/fault/del') return json(FAULTLOG);
    if (u.pathname === '/api/params') return json(params);
    if (u.pathname === '/api/settings') return json(SET);
    if (u.pathname === '/api/wifi/list') return json({ online: true, ssid: 'Home-WiFi', ip: '192.168.1.57', host: 'votol-4e73', rssi: -58, scanBusy: false, scan: [{ s: 'Home-WiFi', r: -58 }, { s: 'Phone-Hotspot', r: -66 }, { s: 'Shop-2.4G', r: -77 }], saved: [{ s: 'Home-WiFi', on: true }, { s: 'Phone-Hotspot', on: false }, { s: 'Shop-2.4G', on: false }], hotspotClients: 1 });
    if (u.pathname === '/api/cloud') return json({ cloud: { online: true, configured: true, http: 201 }, ble: 'locked', bleLeft: 0, bleOn: true });
    if (u.pathname === '/api/ota') return json({ version: '1.8.0', netOn: true, ssid: 'Home-WiFi', connected: true, ip: '192.168.1.57', available: false, latest: '1.8.0', state: 0, progress: 0, msg: 'Up to date (1.8.0)', rolledBack: false });
    if (u.pathname === '/api/profile') return json({ p: [{ have: true, v: [40, 300, 16] }, { have: true, v: [18, 150, 10] }], names: ['Rate of rise', 'Start torque', 'Soft-start grade'], now: [40, 300, 16], have: true });
    if (u.pathname === '/api/files') return json([{ n: '/log/T0042_detail.csv', s: 212300 }, { n: '/log/T0042_sec.csv', s: 31800 }, { n: '/faults.csv', s: 4200 }, { n: '/trips.csv', s: 900 }, { n: '/drag2.csv', s: 720 }, { n: '/drag.csv', s: 320 }]);
    return json({});
  });
  await page.goto('http://votol.local/');
  await page.waitForTimeout(400);
  if (setup) await setup(page);
  await page.waitForTimeout(500);
  await page.screenshot({ path: path.join(ROOT, 'assets/screens', name + '.png'), fullPage: true });
  await page.unrouteAll();
}
(async () => {
  const b = await chromium.launch();
  const ctx = await b.newContext({ viewport: { width: 390, height: 844 }, deviceScaleFactor: 2 });
  const page = await ctx.newPage();
  const tab = t => async p => { await p.click(`nav button[data-t="${t}"]`); await p.waitForTimeout(400); };
  const style = s => async p => {};
  await shot(page, 'web_01_dash_A', live(), style(0));
  await shot(page, 'web_02_dash_regen', live({ kmh: 47, rpm: 405, amp: -38, kw: -2.9, gear: 'M', status: 'BRAKE' }), style(1));
  await shot(page, 'web_03_dash_top', live({ kmh: 112, rpm: 968, amp: 186, kw: 14.1, tc: 61, tm: 78 }), style(2));
  const run = live({ kmh: 146, amp: 418, drag: { ...live().drag, state: 'RUN', rid: '412000', el: 3.06, dist: 62.0, spd: 145.9, peakA: 0, hybrid: true, slipOk: true, slip: 6, gps: true, sp: [sp(1.66, 79.2, 420), sp(0), sp(0), sp(0), sp(0)] } });
  await shot(page, 'web_04_drag_run', run, async p => { await style(0)(p); await tab('drag')(p); });
  const gpsDone = live({ linked: false, kmh: 0, src: 1, drag: { ...live().drag, state: 'DONE', rid: '412000', el: 15.81, dist: 402.3, gps: true, roll: true, sp: [sp(2.90, 39.6, 0), sp(7.36, 92.5, 0), sp(10.61, 131.2, 0), sp(15.81, 140.0, 0), sp(0)] } });
  await shot(page, 'web_05_drag_gps_result', gpsDone, tab('drag'));
  const spinDone = live({ kmh: 0, amp: 0, drag: { ...live().drag, state: 'DONE', el: 8.48, dist: 402.3, spin: true, spinCorr: true, peakA: 520, sp: [sp(1.65, 76.0, 520), sp(3.94, 181.1, 520), sp(5.61, 252.0, 510), sp(8.48, 252.0, 480), sp(0)] } });
  await shot(page, 'web_05b_drag_spin_corrected', spinDone, tab('drag'));
  const k1000 = live({ kmh: 0, amp: 0, drag: { ...live().drag, state: 'DONE', rid: '501000', el: 26.94, dist: 1000, n: 5, target: 2, bestN: 5, haveBest: false, peakA: 210, sp: [sp(3.33, 39.6, 210), sp(7.78, 92.5, 196), sp(11.04, 131.2, 178), sp(15.62, 185.5, 165), sp(26.94, 190.0, 147)] } });
  await shot(page, 'web_05c_drag_1000_result', k1000, tab('drag'));
  await shot(page, 'web_05d_drag_history_1000', k1000, async p => { await tab('drag')(p); await p.click('#histSeg button[data-h="5"]'); });
  await shot(page, 'web_06_log', live({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), tab('log'));
  await shot(page, 'web_07_tune', live({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), tab('tune'));
  await shot(page, 'web_08_tune_confirm', live({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), async p => { await tab('tune')(p); await p.click('#pWrite'); });
  await shot(page, 'web_09_setup', live(), tab('setup'));
  // ---- the same page in English (TH/EN switch, top right)
  const en = await b.newContext({ viewport: { width: 390, height: 844 }, deviceScaleFactor: 2 });
  await en.addInitScript(() => { try { localStorage.vlang = 'en' } catch (e) {} });
  const ep = await en.newPage();
  await shot(ep, 'web_en_01_dash_A', live(), style(0));
  await shot(ep, 'web_en_04_drag_run', run, async p => { await style(0)(p); await tab('drag')(p); });
  await shot(ep, 'web_en_06_log', live({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), tab('log'));
  await shot(ep, 'web_en_07_tune', live({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), tab('tune'));
  await shot(ep, 'web_en_09_setup', live(), tab('setup'));
  // ---- ESP32-S3 (no screen): the web page is the whole user interface
  SET = { ...settings, headless: true };
  const s3 = o => live({ fw: 'VOTOL Monitor 1.7.5 (ESP32-S3)', ...o });
  await shot(page, 's3web_01_dash_A', s3(), style(0));
  await shot(page, 's3web_04_drag_run', s3(run), async p => { await style(0)(p); await tab('drag')(p); });
  await shot(page, 's3web_05_drag_result', s3(spinDone), tab('drag'));
  await shot(page, 's3web_06_log', s3({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), tab('log'));
  await shot(page, 's3web_07_tune', s3({ kmh: 0, rpm: 0, amp: 0, status: 'IDLE' }), tab('tune'));
  await shot(page, 's3web_08_setup', s3(), tab('setup'));
  const wide = await b.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
  const wp = await wide.newPage();
  await shot(wp, 's3web_09_dash_desktop', s3(), async p => {  });
  // ---- computer: every tab at 1440 x 900
  const pc = await b.newContext({ viewport: { width: 1440, height: 900 }, deviceScaleFactor: 1 }), pp = await pc.newPage();
  const still = s3({ kmh: 0, rpm: 0, amp: 0, kw: 0, status: 'IDLE' });
  await shot(pp, 'pc_01_dash', s3(), style(0));
  await shot(pp, 'pc_02_drag', s3(run), tab('drag'));
  await shot(pp, 'pc_03_log', still, tab('log'));
  await shot(pp, 'pc_04_tune', still, tab('tune'));
  await shot(pp, 'pc_05_tune_confirm', still, async p => { await tab('tune')(p); await p.click('#pWrite'); });
  await shot(pp, 'pc_06_setup', still, tab('setup'));
  await b.close();
})();
