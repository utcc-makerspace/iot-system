import { initDashboard } from './mqtt-dashboard.js';
import { initProvision } from './provision.js';
import { initFlasher } from './flasher.js';
import { onPins, sensorWired, getSensorWanted, setSensorWanted, loraWired, getBoardKind, setBoardKind, boardKindLocked } from './pins-state.js';
import { renderWiring, wiringTable } from './wiring.js';
import { initWizard } from './wizard.js';
import { initLessons } from './lessons.js';
import { initSite } from './site.js';
import { store } from './util.js';

// ---------- tabs ----------
const tabs = document.querySelectorAll('.tab');
function showTab(name) {
  tabs.forEach(t => t.classList.toggle('active', t.dataset.tab === name));
  document.querySelectorAll('.panel').forEach(p => p.classList.toggle('active', p.id === `tab-${name}`));
  try { localStorage.setItem('hub.tab', name); } catch {}
}
tabs.forEach(t => t.addEventListener('click', () => showTab(t.dataset.tab)));
// first visit (never finished setup, never connected a broker): start by picking the job
let savedTab = null;
try { savedTab = localStorage.getItem('hub.tab'); } catch {}
showTab(savedTab || (!store('hub.wizardDone') && !store('hub.mqtt') ? 'site' : 'dashboard'));

// ---------- feature detection ----------
if (!('serial' in navigator)) document.getElementById('serial-warning').hidden = false;

initSite(document.getElementById('site'), showTab);
initDashboard();
initProvision();
initFlasher();
initWizard(document.getElementById('wizard'), showTab);
initLessons(document.getElementById('lessons'), showTab);

// ---------- overview: wiring follows the relay pin selection ----------
const $ = id => document.getElementById(id);
onPins(pins => {
  const sensor = sensorWired(), lora = loraWired();
  renderWiring($('ov-wiring'), pins, { sensor, lora });
  $('ov-wiring-table').replaceChildren(wiringTable(pins, sensor, lora));
  $('ov-kind').value = getBoardKind();
  $('ov-kind').disabled = boardKindLocked();
  $('ov-kind').title = boardKindLocked() ? 'ตามบอร์ดที่ต่อ USB อยู่' : '';
  $('ov-lora-notes').hidden = !lora;
  $('ov-wiring-count').textContent = `รีเลย์ ${pins.length} ช่อง${sensor ? ' + SHT31' : ''}${lora ? ' + LoRa' : ''}`;
  $('ov-sensor').checked = getSensorWanted();
  $('ov-sensor-note').hidden = !getSensorWanted() || sensor;
});
$('ov-sensor').addEventListener('change', e => setSensorWanted(e.target.checked));
$('ov-kind').addEventListener('change', e => setBoardKind(e.target.value));
$('ov-edit-pins').addEventListener('click', () => {
  showTab('provision');
  $('pin-picker').scrollIntoView({ behavior: 'smooth', block: 'start' });
});
