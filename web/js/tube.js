// Water tube node (AWD rice field): USB settings, dashboard level card and the gateway's pump rule.
import { el, toast } from './util.js';

export const isTube = info => info?.role === 'lora_tube';
const cm = mm => (mm / 10).toFixed(1).replace('-', '−');
const lvl = c => `${c > 0 ? '+' : ''}${c.toFixed(1)}`.replace('-', '−');
export const TUBE_ERR = {
  no_data: 'เซ็นเซอร์ไม่ส่งค่า — ตรวจไฟเลี้ยง และสาย TX ของ A02YYUW → GPIO34',
  unstable: 'ค่าแกว่ง — เช็ดหัวเซ็นเซอร์ และตรวจว่าท่อตั้งตรง',
  out_of_range: 'วัดได้ไกลเกินก้นท่อ — ตรวจความยาวท่อที่ตั้งไว้',
};
const NEAR = 'น้ำใกล้เซ็นเซอร์กว่า 30 ซม. ค่าอาจเพี้ยน';

// ---------- USB tab ----------
export function tubeStatus(t) {
  if (t.ok === undefined) return 'กำลังวัด…';
  if (!t.ok) return `⚠ ${TUBE_ERR[t.error] || t.error}`;
  return `${lvl(t.level_mm / 10)} ซม. · ห่างน้ำ ${cm(t.dist_mm)} ซม.${t.near ? ` · ⚠ ${NEAR}` : ''}`;
}
export const battText = v => (v ? `${v.toFixed(2)} V ${v >= 3.7 ? '(ดี)' : v >= 3.5 ? '(ใกล้หมด)' : '(ต้องชาร์จ)'}` : 'ไม่ได้ต่อตัววัด');

export function fillTubeForm(form, info) {
  const f = form.elements, t = info.tube;
  f.lora_node.value = info.lora.node;
  f.tube_interval.value = t.interval_s / 60;
  f.tube_height.value = t.height_mm / 10;
  f.tube_depth.value = t.depth_mm / 10;
  f.tube_factor.value = (t.factor / 1000).toFixed(3);
}
export function readTubeForm(form) {
  const f = form.elements;
  return {
    interval_s: Math.round(Number(f.tube_interval.value) * 60),
    height_mm: Math.round(Number(f.tube_height.value) * 10),
    depth_mm: Math.round(Number(f.tube_depth.value) * 10),
    factor: Math.round(Number(f.tube_factor.value) * 1000),
  };
}
/** Correction factor from one ruler measurement; needs a good live reading. */
export function initTubeCalibration(form, readInfo) {
  document.getElementById('tube-calibrate').addEventListener('click', async () => {
    const f = form.elements, real = Number(f.tube_real.value);
    if (!(real >= 30 && real <= 150)) return toast('ใส่ระยะจริงจากหัวเซ็นเซอร์ถึงผิวน้ำ 30–150 ซม.');
    const t = (await readInfo())?.tube;
    if (!t?.ok || t.near) return toast('ยังไม่มีค่าที่ใช้ได้จากเซ็นเซอร์ — ดูบรรทัด “ระดับน้ำ”', 5000);
    const k = real * 10 / t.dist_mm;
    if (k < 0.9 || k > 1.1) return toast(`ต่างจากเซ็นเซอร์เกิน 10% (อ่านได้ ${cm(t.dist_mm)} ซม.) — วัดใหม่ หรือตรวจการติดตั้ง`, 7000);
    f.tube_factor.value = k.toFixed(3);
    toast(`ตัวคูณแก้ค่า = ${k.toFixed(3)} — กด “บันทึกลงบอร์ด” เพื่อใช้`, 6000);
  });
}

// ---------- dashboard ----------
const agoText = ts => {
  if (!ts) return 'ไม่ทราบเวลา';
  const m = Math.max(0, Math.round(Date.now() / 60000 - ts / 60));
  return m < 1 ? 'เมื่อครู่' : m < 90 ? `${m} นาทีก่อน` : `${Math.round(m / 60)} ชม.ก่อน`;
};

export function waterBlock(d, online) {
  const w = d.water;
  if (!w) return el('div', { class: 'sensor-bad' }, 'ยังไม่มีค่าระดับน้ำ');
  if (!w.ok) return el('div', { class: 'sensor-bad' }, `⚠ ${TUBE_ERR[w.error] || w.error} (${agoText(w.ts)})`);
  return el('div', {},
    el('div', { class: `sensor${online ? '' : ' stale'}` },
      el('div', { class: 'sensor-item hum' }, el('div', { class: 'sensor-lbl' }, '💧 ระดับน้ำ (ผิวดิน = 0)'), el('div', { class: 'sensor-val' }, el('b', {}, lvl(w.level)), ' ซม.')),
      el('div', { class: 'sensor-item' }, el('div', { class: 'sensor-lbl' }, '🔋 แบตเตอรี่'), el('div', { class: 'sensor-val' }, w.batt ? el('b', {}, w.batt.toFixed(2)) : '—', w.batt ? ' V' : ''))),
    el('p', { class: 'small-note muted' }, `วัด${w.ts ? 'เมื่อ ' : ' '}${agoText(w.ts).replace('เมื่อครู่', 'ครู่นี้')} · ห่างน้ำ ${w.dist.toFixed(1)} ซม.${d.info?.interval ? ` · ส่งทุก ${Math.round(d.info.interval / 60)} นาที` : ''}`),
    w.near ? el('p', { class: 'small-note warn-ink' }, `⚠ ${NEAR}`) : null,
    w.batt && w.batt < 3.5 ? el('p', { class: 'small-note warn-ink' }, '⚠ แบตต่ำ ควรชาร์จหรือเปลี่ยน') : null);
}

const MODES = { awd: ['เปียกสลับแห้ง', -15, 5], flower: ['ออกดอก (ขังน้ำ)', 2, 5], stop: ['ก่อนเก็บเกี่ยว (ไม่เปิดเอง)', -15, 5] };
const LOCKS = {
  lost_data: 'ไม่ได้ค่าจากท่อ 3 รอบขณะปั๊มเดิน',
  max_run: 'ปั๊มเดินครบเวลาสูงสุดแล้วน้ำยังไม่ถึงระดับ',
  manual_off: 'มีคนปิดปั๊มเองระหว่างที่ระบบกำลังเติมน้ำ',
};

/** State line of the rule. */
export function pumpText(p, on) {
  if (!p.en) return ['ปิดอยู่', 'off'];
  if (p.lock) return [`ล็อก: ${LOCKS[p.lock] || p.lock}`, 'err'];
  if (on) return ['ปั๊มกำลังเดิน', 'on'];
  if (!p.has_data) return ['รอค่าแรกจากท่อ', 'busy'];
  return [p.mode === 'stop' ? 'ไม่เปิดเองในช่วงนี้' : `รอน้ำลดถึง ${lvl(p.on)} ซม.`, 'on'];
}

/** Pump card on a gateway. `edits` keeps unsaved input across redraws. */
export function pumpBlock(d, { online, tubes, publish, edits, redraw }) {
  const p = d.pump, on = !!d.states[p.ch];
  const [text, cls] = pumpText(p, on);
  const v = edits.v;
  const set = o => { edits.v = { ...edits.v, ...o }; };
  const num = (key, label, min, max, step) => el('label', {}, label, el('input', { type: 'number', min, max, step, value: v[key], required: true, oninput: e => set({ [key]: e.target.value }) }));
  const pick = (key, label, options, after) => {
    const s = el('select', { onchange: e => { set({ [key]: e.target.value }); after?.(e.target.value); } }, options.map(([val, t]) => el('option', { value: val }, t)));
    s.value = String(v[key]);
    return el('label', {}, label, s);
  };
  const save = e => {
    e.preventDefault();
    if (!e.target.reportValidity()) return;
    const v = edits.v;                                     // the edited values, not those of the last redraw
    const n = { en: v.en === '1', node: +v.node, ch: +v.ch, mode: v.mode, on: +v.on, off: +v.off, max_min: +v.max_min };
    if (n.off - n.on < 2) return toast('ระดับปิดต้องสูงกว่าระดับเปิดอย่างน้อย 2 ซม.');
    if (publish(n)) { edits.v = null; redraw(); }
  };
  const nodes = [...new Set([...tubes, String(p.node)])];
  return el('div', { class: 'pump-rule' },
    el('div', { class: 'row pump-head' }, el('b', {}, '🚰 ปั๊มตามระดับน้ำ'), el('span', { class: `pill ${cls}` }, text)),
    p.lock ? el('div', { class: 'row' }, el('span', { class: 'small-note warn-ink' }, 'ไปตรวจปั๊มและท่อก่อน แล้วจึงปลดล็อก'),
      el('button', { type: 'button', class: 'btn small', disabled: !online, onclick: () => confirm('ตรวจปั๊มและท่อแล้ว? หลังปลดล็อก ปั๊มอาจเปิดเองเมื่อน้ำต่ำ') && publish({ reset: true }) }, 'ตรวจแล้ว — ปลดล็อก')) : null,
    !v ? el('div', { class: 'row' },
      el('span', { class: 'small-note muted' }, p.en ? `ท่อโหนด ${p.node} → CH${p.ch} · ${MODES[p.mode][0]} · เปิด ${lvl(p.on)} ปิด ${lvl(p.off)} ซม. · นานสุด ${p.max_min} นาที` : 'ให้เกตเวย์เปิด-ปิดปั๊มจากค่าของท่อดูน้ำ'),
      el('button', { type: 'button', class: 'btn small', disabled: !online, onclick: () => { edits.v = { ...p, en: p.en ? '1' : '0' }; redraw(); } }, 'ตั้งค่า'))
      : el('form', { class: 'pump-form', onsubmit: save },
        pick('en', 'การทำงาน', [['0', 'ปิด'], ['1', 'เปิดใช้']]),
        pick('mode', 'ระยะข้าว', Object.entries(MODES).map(([k, m]) => [k, m[0]]), m => { set({ on: MODES[m][1], off: MODES[m][2] }); redraw(); }),
        pick('node', 'ท่อดูน้ำ', nodes.map(n => [n, `โหนด ${n}`])),
        pick('ch', 'รีเลย์ปั๊มบนเกตเวย์', (d.info?.relays || []).map(r => [String(r.ch), `CH${r.ch}`])),
        num('on', 'เปิดเมื่อน้ำถึง (ซม.)', -25, 8, 0.5), num('off', 'ปิดเมื่อน้ำถึง (ซม.)', -23, 10, 0.5),
        num('max_min', 'เดินต่อเนื่องได้นานสุด (นาที)', 1, 2880, 1),
        el('p', { class: 'small-note muted' }, 'ปิดปั๊มและล็อกเองเมื่อไม่ได้ค่า 3 รอบหรือเดินครบเวลา · อย่าตั้งเวลาหรือกฎอุณหภูมิกับช่องเดียวกัน · บันทึกแล้วปั๊มจะปิดก่อน'),
        el('div', { class: 'actions' }, el('button', { class: 'btn primary small', type: 'submit', disabled: !online }, 'บันทึกลงเกตเวย์'),
          el('button', { class: 'btn small', type: 'button', onclick: () => { edits.v = null; redraw(); } }, 'ยกเลิก'))));
}
