// LoRa (SX1276 / RFM95) helpers shared by the flash, USB and dashboard tabs.
import { el, toast } from './util.js';
import { headerPosition, SAFE_PINS } from './pin-picker.js';

// Must match lora_radio.h and SAFE_PINS / DEFAULT_PINS of the LoRa firmwares.
export const LORA_PINS = [
  { name: 'SCK', gpio: 18 }, { name: 'MISO', gpio: 19 }, { name: 'MOSI', gpio: 23 },
  { name: 'NSS (CS)', gpio: 5 }, { name: 'RST', gpio: 14 }, { name: 'DIO0 (G0 / IRQ)', gpio: 26 },
];
export const LORA_DEFAULT_RELAYS = [16, 17, 25, 27];
export const LORA_SAFE_PINS = SAFE_PINS.filter(g => !LORA_PINS.some(p => p.gpio === g));
/** Module wires in drawing order, left to right (real modules order their pins differently). */
export const LORA_WIRES = [
  { pin: '3V3', from: '3V3', color: '#dc2626', note: 'ไฟเลี้ยงโมดูล 3.3V (ห้ามใช้ 5V)' },
  { pin: 'DIO0', from: 26, color: '#4d7c0f', note: 'โมดูลแจ้งว่ารับ/ส่งเสร็จ (G0 / IRQ)' },
  { pin: 'RST', from: 14, color: '#c08457', note: 'รีเซ็ตโมดูล' },
  { pin: 'GND', from: 'GND', color: '#26282c', note: 'กราวด์' },
  { pin: 'NSS', from: 5, color: '#0f766e', note: 'เลือกชิป (CS)' },
  { pin: 'SCK', from: 18, color: '#2563eb', note: 'SPI clock' },
  { pin: 'MISO', from: 19, color: '#92400e', note: 'SPI ข้อมูลจากโมดูล' },
  { pin: 'MOSI', from: 23, color: '#64748b', note: 'SPI ข้อมูลไปโมดูล' },
];
export const isNode = info => info?.role === 'lora_node';
/** Field boards without Wi-Fi / MQTT settings: relay node and water tube. */
export const isField = info => isNode(info) || info?.role === 'lora_tube';

export const ROLES = {
  wifi: { name: 'Wi-Fi', icon: '📶', text: 'รีเลย์ + เซ็นเซอร์ ต่อ Wi-Fi โดยตรง ไม่ต้องมีโมดูล LoRa' },
  gateway: { name: 'เกตเวย์ LoRa', icon: '🛰️', text: 'อยู่ในที่ที่มี Wi-Fi รับส่ง LoRa กับโหนด แล้วเชื่อมเข้าแดชบอร์ด (ใช้ 1 ตัว)' },
  node: { name: 'โหนด LoRa', icon: '🌱', text: 'อยู่ในแปลงที่ไม่มี Wi-Fi อ่านเซ็นเซอร์และสั่งรีเลย์ผ่าน LoRa (สูงสุด 8 ตัว)' },
};

const RADIO_ERR = {
  not_found: 'หาโมดูล LoRa ไม่เจอ — ตรวจสาย 3V3, GND, SCK, MISO, MOSI, NSS และ RST',
  no_dio0: 'ส่งแล้วไม่ได้รับสัญญาณตอบจากโมดูล — ตรวจสาย DIO0 → GPIO26',
  config_failed: 'โมดูลไม่รับค่าที่ตั้ง — ตรวจสายและแหล่งจ่าย 3V3',
  tx_failed: 'ส่งสัญญาณไม่ได้ — ตรวจสายและแหล่งจ่าย 3V3',
  rx_failed: 'เปิดรับสัญญาณไม่ได้ — ตรวจสายและแหล่งจ่าย 3V3',
};

/** Signal text: what matters is the margin above the weakest signal the chosen speed can decode. */
export function signalText(rssi) {
  if (!Number.isFinite(rssi)) return '—';
  return `${rssi} dBm ${rssi >= -100 ? '(ดี)' : rssi >= -115 ? '(พอใช้)' : '(อ่อน)'}`;
}

/** One line for the board info list. */
export function loraStatus(info) {
  const l = info.lora;
  if (!l.has_code) return '⚠ ยังไม่ได้ตั้งรหัสกลุ่ม — โมดูลยังไม่ส่งสัญญาณ';
  if (!l.radio) return `⚠ ${RADIO_ERR[l.error] || l.error || 'โมดูลไม่พร้อม'}`;
  const f = `${(l.khz / 1000).toFixed(1)} MHz`;
  if (isField(info)) return l.joined ? `${f} · เชื่อมกับเกตเวย์แล้ว · สัญญาณ ${signalText(l.rssi)}` : `${f} · กำลังหาเกตเวย์…`;
  const on = (l.nodes || []).filter(n => n.online).length;
  const dup = (l.nodes || []).filter(n => n.duplicate).map(n => n.node);
  return `${f} · โหนดออนไลน์ ${on}${dup.length ? ` · ⚠ มีบอร์ดใช้หมายเลขซ้ำ: ${dup.join(', ')}` : ''}`;
}

/** Wiring list for the module. */
export function loraWiring(sharedPower = false) {
  const row = (m, b, pos) => el('tr', {}, el('td', {}, el('b', {}, m)), el('td', { class: 'gpio' }, b), el('td', {}, pos));
  return el('div', {},
    el('div', { class: 'lora-warn' },
      el('b', {}, 'ก่อนจ่ายไฟ: '), 'ต่อเสาอากาศก่อนเสมอ (ส่งโดยไม่มีเสาอาจทำให้โมดูลเสีย) · ใช้ไฟ ', el('b', {}, '3V3 เท่านั้น ห้าม 5V'),
      ' · โมดูลต้องเป็นรุ่น 868/915 MHz — รุ่น 433 MHz ใช้ย่าน 920–925 MHz ไม่ได้'),
    el('div', { class: 'table-wrap' }, el('table', { class: 'pinmap' },
      el('thead', {}, el('tr', {}, el('th', {}, 'ขาโมดูล LoRa'), el('th', {}, 'ESP32'), el('th', {}, 'ตำแหน่งบน DevKitC'))),
      el('tbody', {}, row('VCC / 3.3V', '3V3', headerPosition('3V3') + (sharedPower ? ' — ใช้ร่วมกับ SHT31 ผ่านเบรดบอร์ดหรือจุดต่อร่วม' : '')), row('GND', 'GND', headerPosition('GND')),
        ...LORA_PINS.map(p => row(p.name, `GPIO${p.gpio}`, headerPosition(p.gpio)))))));
}

/** Random group code without look-alike characters, about 95 bits. */
export function newGroupCode() {
  const abc = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
  const c = [...crypto.getRandomValues(new Uint8Array(19))].map(b => abc[b % 32]).join('');
  return `${c.slice(0, 5)}-${c.slice(5, 10)}-${c.slice(10, 15)}-${c.slice(15)}`;
}

export function initLoraForm(form) {
  const f = form.elements;
  document.getElementById('lora-new-code').addEventListener('click', () => {
    f.lora_code.value = newGroupCode();
    f.lora_code.select();
    navigator.clipboard?.writeText(f.lora_code.value).then(() => toast('สร้างและคัดลอกรหัสกลุ่มแล้ว — ใช้รหัสเดียวกันกับเกตเวย์และทุกโหนด', 6000), () => {});
  });
}

export function fillLoraForm(form, info) {
  const f = form.elements, l = info.lora;
  f.lora_khz.value = String(l.khz);
  if (f.lora_khz.value !== String(l.khz)) { f.lora_khz.append(el('option', { value: l.khz }, `${l.khz / 1000} MHz`)); f.lora_khz.value = String(l.khz); }
  f.lora_sf.value = String(l.sf);
  if (f.lora_sf.value !== String(l.sf)) { f.lora_sf.append(el('option', { value: l.sf }, `SF${l.sf}`)); f.lora_sf.value = String(l.sf); }
  f.lora_dbm.value = l.dbm;
  // keep a code that was just typed or generated, so it can be saved on the next board too
  f.lora_code.placeholder = l.has_code ? '(เว้นว่าง = ใช้รหัสเดิมในบอร์ด)' : 'กด “สร้างรหัส” หรือวางรหัสของกลุ่ม';
  f.lora_code.required = !l.has_code;
  if (isNode(info)) {
    f.lora_node.value = l.node;
    f.lora_report.value = l.report_s;
    f.lora_lost.value = Math.round(l.lost_off_s / 60 * 10) / 10;
    f.lora_max.value = Math.round(l.max_on_s / 60 * 10) / 10;
  }
}

export function readLoraForm(form, info) {
  const f = form.elements;
  const o = { khz: Number(f.lora_khz.value), sf: Number(f.lora_sf.value), dbm: Number(f.lora_dbm.value) };
  if (f.lora_code.value.trim()) o.code = f.lora_code.value.trim();
  if (isField(info)) o.node = Number(f.lora_node.value);
  if (isNode(info)) {
    o.report_s = Number(f.lora_report.value);
    o.lost_off_s = Math.round(Number(f.lora_lost.value) * 60);
    o.max_on_s = Math.round(Number(f.lora_max.value) * 60);
    if (o.lost_off_s < o.report_s * 3) throw new Error('เวลาตัดรีเลย์เมื่อขาดการติดต่อ ต้องไม่น้อยกว่า 3 เท่าของรอบส่งข้อมูล');
  }
  return o;
}
