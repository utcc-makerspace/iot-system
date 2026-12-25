// "Where will you install it?": picks the menu entries and steps that fit the job, and plans large rice fields.
import { el, store } from './util.js';
import { setBoardKind, setSensorWanted } from './pins-state.js';
import { chooseTube } from './flasher.js';

const KEY = 'hub.site', PLAN_KEY = 'hub.sitePlan';
const NODES_PER_GATEWAY = 8;                                         // MAX_NODES in lora_proto.h
const FREQS = ['920.4', '921.4', '922.4', '923.2', '924.4'];         // the choices in the USB tab
const TUBE = 'awd-tube.html', TWIN = 'farm-twin.html';

const flashAs = (kind, sensor) => go => { setSensorWanted(sensor); setBoardKind(kind); go('flash'); };
export const SITES = {
  learn: {
    icon: '🏠', name: 'เรียนรู้ / บ้าน / โรงเรือน', where: 'มี Wi-Fi ถึงจุดติดตั้ง',
    kit: 'ESP32 + รีเลย์ + SHT31', state: ['พร้อมใช้', 'on'],
    menu: ['start', 'learn', 'dashboard', 'provision', 'flash', 'overview', TWIN],
    steps: [
      ['ทำตามตัวช่วยทีละขั้น', 'ต่อสาย ลงโปรแกรม ตั้ง Wi-Fi และทดสอบ', 'เริ่มต้นใช้งาน', go => go('start')],
      ['เรียนจากบทเรียน', 'ใบงานตั้งแต่ไฟ LED จนถึงสั่งงานผ่าน MQTT', 'เปิดบทเรียน', go => go('learn')],
      ['ควบคุมและตั้งเวลา', 'เปิด-ปิดรีเลย์ ดูอุณหภูมิ ตั้งเวลา และตั้งเงื่อนไข', 'เปิดแดชบอร์ด', go => go('dashboard')],
    ],
  },
  plot: {
    icon: '🌾', name: 'นา 1 แปลง', where: 'ท่อดูน้ำอยู่ไกล Wi-Fi ใช้ LoRa',
    kit: 'ท่อดูน้ำ 1 จุด + เกตเวย์คุมปั๊ม', state: ['รุ่นทดลอง', 'busy'],
    menu: [TUBE, 'dashboard', 'provision', 'flash', 'overview'],
    steps: [
      ['ดูแบบท่อดูน้ำ', 'ขนาดท่อ ผังต่อสาย กฎปั๊ม และคำนวณแบต', 'เปิดแบบท่อ', TUBE],
      ['ลงโปรแกรมเกตเวย์', 'วางที่ปั๊มซึ่งมีไฟและอินเทอร์เน็ต', 'ไปแฟลชเกตเวย์', flashAs('gateway', false)],
      ['ลงโปรแกรมโหนดท่อดูน้ำ', 'รุ่นทดลอง ยังไม่ได้ลองกับอุปกรณ์จริง', 'ไปแฟลชโหนดท่อ', go => { chooseTube(); go('flash'); }],
      ['ตั้งรหัสกลุ่มให้ตรงกัน', 'ความถี่ ความเร็ว และรหัสกลุ่มต้องเหมือนกันทั้งสองบอร์ด', 'ตั้งค่าผ่าน USB', go => go('provision')],
      ['ทดสอบระยะก่อนฝังท่อ', 'วางโหนดที่จุดจริง แล้วดูความแรงสัญญาณบนแดชบอร์ด', 'เปิดแดชบอร์ด', go => go('dashboard')],
      ['ตั้งกฎปั๊ม', 'ในการ์ดเกตเวย์ เลือกระยะข้าว ระดับเปิด-ปิด และเวลาสูงสุด', 'เปิดแดชบอร์ด', go => go('dashboard')],
    ],
  },
  large: {
    icon: '🚜', name: 'นาแปลงใหญ่', where: 'หลายท่อ หลายปั๊ม ระยะไกล',
    kit: 'หลายเกตเวย์ + โหนดท่อ + ตัวทวนถ้าจำเป็น', state: ['รุ่นทดลอง', 'busy'],
    menu: [TUBE, 'dashboard', 'provision', 'flash', 'overview'],
    steps: [
      ['ทดลอง 1 แปลงให้ผ่านก่อน', 'วัดระยะ อายุแบต และความแม่นของท่อจริง ก่อนซื้อทั้งชุด', 'เปิดแบบท่อ', TUBE],
      ['วางแผนด้านล่างนี้', 'ได้จำนวนอุปกรณ์และตารางแบ่งโซน', 'ไปที่ตัววางแผน', () => document.getElementById('site-plan').scrollIntoView({ behavior: 'smooth' })],
      ['ติดตั้งทีละโซน', 'เริ่มจากเกตเวย์ของโซน แล้วค่อยเพิ่มโหนดทีละตัว', 'ไปแฟลชเกตเวย์', flashAs('gateway', false)],
    ],
  },
};
export const getSite = () => (SITES[store(KEY)] ? store(KEY) : null);

/** Equipment for a large field. Each gateway sits at one pump; every other pump gets its own LoRa node. */
export function planField({ tubes, pumps, far, net }) {
  let gateways = 1;
  while (tubes + Math.max(0, pumps - gateways) > gateways * NODES_PER_GATEWAY) gateways++;
  const pumpNodes = Math.max(0, pumps - gateways);
  const nodes = [...Array.from({ length: tubes }, (_, i) => `ท่อ ${i + 1}`), ...Array.from({ length: pumpNodes }, (_, i) => `ปั๊ม ${gateways + i + 1}`)];
  // spread evenly, so no zone starts out full while another is empty
  const zones = Array.from({ length: gateways }, (_, z) => ({
    name: `โซน ${z + 1}`, freq: FREQS[z % FREQS.length], reused: z >= FREQS.length, pump: z < pumps ? `ปั๊ม ${z + 1}` : null, nodes: [],
  }));
  nodes.forEach((n, i) => zones[i % gateways].nodes.push(n));
  return { gateways, pumpNodes, zones, routers: net === 'wifi' ? 0 : gateways, repeaters: far > 2500 ? 'need' : far > 1000 ? 'maybe' : 'no' };
}

let container, go, tabsEl;

export function initSite(box, showTab) {
  container = box; go = showTab; tabsEl = document.querySelector('.tabs');
  document.getElementById('site-chip').addEventListener('click', () => go('site'));
  applyMenu();
  render();
}

function choose(key) {
  store(KEY, key);
  if (key === 'learn') setBoardKind('wifi');                         // drop a LoRa board left over from a field job
  applyMenu();
  render();
  container.querySelector('.site-card.active')?.focus();
}

/** Show only the menu entries of the chosen job; without a choice everything stays visible. */
function applyMenu() {
  const site = SITES[getSite()];
  for (const n of tabsEl.children) {
    const id = n.dataset.tab || n.getAttribute('href');
    n.hidden = !!site && id !== 'site' && !site.menu.includes(id);
  }
  const chip = document.getElementById('site-chip');
  chip.hidden = !site;
  if (site) chip.textContent = `${site.icon} ${site.name} · เปลี่ยน`;
}

function render() {
  const key = getSite(), site = SITES[key];
  container.replaceChildren(
    el('div', { class: 'site-head' },
      el('h2', {}, 'จะติดตั้งที่ไหน?'),
      el('p', { class: 'muted' }, 'เลือกงานก่อน แล้วเมนูจะเหลือเฉพาะส่วนที่ต้องใช้ เปลี่ยนได้ทุกเมื่อ')),
    el('div', { class: 'site-cards' }, Object.entries(SITES).map(([k, s]) => el('button', {
      type: 'button', class: `site-card${k === key ? ' active' : ''}`, 'aria-pressed': String(k === key), onclick: () => choose(k),
    },
      el('span', { class: 'site-icon', 'aria-hidden': 'true' }, s.icon), el('b', {}, s.name),
      el('span', {}, s.where), el('span', { class: 'muted' }, s.kit), el('span', { class: `pill ${s.state[1]}` }, s.state[0])))),
    ...(site ? [stepsCard(site)] : []),
    ...(key === 'large' ? [planCard()] : []),
    ...(site ? [el('p', {}, el('button', { type: 'button', class: 'btn small', onclick: () => choose(null) }, 'แสดงเมนูทั้งหมด'))] : []));
}

function stepsCard(site) {
  return el('div', { class: 'card' },
    el('div', { class: 'card-head' }, el('h2', {}, `ขั้นตอน: ${site.name}`)),
    el('ol', { class: 'site-steps' }, site.steps.map(([title, text, label, to]) => el('li', {},
      el('div', {}, el('b', {}, title), el('span', { class: 'muted' }, text)),
      !label ? el('span', { class: 'pill off' }, 'ยังไม่พร้อม')
        : typeof to === 'string' ? el('a', { class: 'btn small', href: to }, label)
          : el('button', { type: 'button', class: 'btn small', onclick: () => to(go) }, label)))));
}

function planCard() {
  const saved = { tubes: 20, pumps: 3, far: 1500, net: '4g', owners: 'one', ...(store(PLAN_KEY) || {}) };
  const out = el('div', {});
  const num = (name, text, min, max, step = 1) => el('label', {}, text, el('input', { type: 'number', name, min, max, step, value: saved[name], required: true }));
  const pick = (name, text, options) => {
    const s = el('select', { name }, options.map(([v, t]) => el('option', { value: v }, t)));
    s.value = saved[name];
    return el('label', {}, text, s);
  };
  const form = el('form', { class: 'site-form', onsubmit: e => e.preventDefault() },
    num('tubes', 'จำนวนท่อดูน้ำ (แปลงย่อยละ 1)', 1, 100),
    num('pumps', 'จำนวนปั๊ม / จุดเปิดน้ำ', 1, 40),
    num('far', 'จุดที่ไกลเกตเวย์ที่สุด (เมตร)', 50, 10000, 50),
    pick('net', 'อินเทอร์เน็ตที่จุดวางเกตเวย์', [['wifi', 'มี Wi-Fi'], ['4g', 'ใช้ 4G']]),
    pick('owners', 'เจ้าของแปลง', [['one', 'รายเดียว'], ['many', 'หลายราย']]));
  const update = () => {
    if (!form.checkValidity()) return out.replaceChildren(el('p', { class: 'field-note warn' }, 'กรอกตัวเลขให้อยู่ในช่วงที่กำหนด'));
    const f = Object.fromEntries(new FormData(form));
    const v = { ...f, tubes: +f.tubes, pumps: +f.pumps, far: +f.far };
    store(PLAN_KEY, v);
    showPlan(out, v, planField(v));
  };
  form.addEventListener('input', update);
  update();
  return el('div', { class: 'card', id: 'site-plan' },
    el('div', { class: 'card-head' }, el('h2', {}, 'วางแผนนาแปลงใหญ่'), el('span', { class: 'pill busy' }, 'ค่าประเมินเบื้องต้น')),
    form, out);
}

function showPlan(out, v, p) {
  const tile = (n, text, note) => el('div', { class: 'site-tile' }, el('b', {}, String(n)), el('span', {}, text), el('span', { class: 'muted' }, note));
  const notes = [
    ...(p.repeaters === 'need' ? [`ระยะ ${v.far.toLocaleString()} ม. ไกลเกินจะหวังส่งตรง ย้ายเกตเวย์เข้าใกล้แปลง หรือใช้ตัวทวน (เฟิร์มแวร์ตัวทวนยังไม่มี)`] : []),
    ...(p.repeaters === 'maybe' ? ['ระยะเกิน 1 กม. ไม่แน่นอน ลองยกเสาและใช้ SF11 วัดในแปลงจริงก่อนซื้อตัวทวน'] : []),
    ...(p.zones.some(z => z.reused) ? ['มีมากกว่า 5 โซน ต้องใช้ความถี่ซ้ำ ให้โซนที่ความถี่ซ้ำกันอยู่ไกลกันที่สุด'] : []),
    ...(v.owners === 'many' ? ['หลายเจ้าของ: หน้าเว็บนี้ยังแยกสิทธิ์ไม่ได้ ใครมีรหัส broker เดียวกันจะสั่งปั๊มได้ทุกตัว ต้องแยกบัญชี broker ของแต่ละราย'] : []),
    'แต่ละโซนใช้รหัสกลุ่มของตัวเอง ห้ามใช้ซ้ำข้ามโซน',
    'ปั๊มทุกตัวควรมีเบรกเกอร์และสวิตช์ตัดด้วยมือ',
  ];
  out.replaceChildren(
    el('div', { class: 'site-tiles' },
      tile(p.gateways, 'เกตเวย์', 'วางที่ปั๊ม ตัวละ 1 โซน'),
      tile(v.tubes, 'โหนดท่อดูน้ำ', 'ใช้แบต'),
      tile(p.pumpNodes, 'โหนดคุมปั๊ม', 'สำหรับปั๊มที่ไม่มีเกตเวย์'),
      tile({ need: `${p.gateways}+`, maybe: `0–${p.gateways}`, no: 0 }[p.repeaters], 'ตัวทวนสัญญาณ', p.repeaters === 'no' ? 'น่าจะไม่ต้องใช้' : 'รอผลวัดในแปลง'),
      tile(p.routers, 'เราเตอร์ 4G', p.routers ? 'โซนละ 1 ตัว' : 'ใช้ Wi-Fi ที่มี')),
    el('h3', { class: 'sub-h' }, 'แบ่งโซน'),
    el('div', { class: 'table-wrap' }, el('table', { class: 'pinmap' },
      el('thead', {}, el('tr', {}, ['โซน', 'ความถี่', 'ปั๊มที่เกตเวย์', 'โหนดหมายเลข 1–8', 'ใช้ไป'].map(t => el('th', {}, t)))),
      el('tbody', {}, p.zones.map(z => el('tr', {},
        el('td', {}, el('b', {}, z.name)), el('td', { class: 'mono' }, `${z.freq} MHz${z.reused ? ' (ซ้ำ)' : ''}`), el('td', {}, z.pump || '—'),
        el('td', {}, el('div', { class: 'site-nodes' }, z.nodes.map((n, i) => el('span', { class: n.startsWith('ปั๊ม') ? 'pumpnode' : '' }, `${i + 1}: ${n}`)))),
        el('td', {}, `${z.nodes.length}/${NODES_PER_GATEWAY}`)))))),
    el('p', { class: 'muted small-note' }, 'แบ่งตามจำนวนให้เท่ากันเท่านั้น ตอนติดตั้งจริงให้จัดท่อเข้าโซนของเกตเวย์ที่อยู่ใกล้ที่สุด'),
    el('ul', { class: 'wiring-notes' }, notes.map(n => el('li', {}, n))));
}
