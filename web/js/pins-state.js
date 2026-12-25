// Relay pin selection shared by the pin picker (USB tab) and the wiring diagrams (USB + overview tabs).
// Remembered per browser so the overview shows the last wiring you planned or read from a board.
// Also whether the optional SHT31 sensor (I2C on GPIO21/22) is drawn in the wiring diagrams.
import { store } from './util.js';
import { DEFAULT_PINS } from './pin-picker.js';
import { ROLES, LORA_PINS, LORA_DEFAULT_RELAYS } from './lora.js';

const KEY = 'hub.relayPins';
const SENSOR_KEY = 'hub.sensorWiring';
const KIND_KEY = 'hub.boardKind';
export const SENSOR_PINS = [21, 22];   // SDA, SCL
let pins = (store(KEY) || DEFAULT_PINS).slice();
let sensor = store(SENSOR_KEY) ?? true;
let kind = ROLES[store(KIND_KEY)] ? store(KIND_KEY) : 'wifi';   // which firmware the diagrams are drawn for
let locked = false;                    // a connected board decides the kind
let wifiPins = null;                   // relay pins to go back to when leaving LoRa
const isRadio = g => LORA_PINS.some(p => p.gpio === g);
const listeners = new Set();
const notify = () => { for (const fn of listeners) fn(getPins()); };

export const getPins = () => pins.slice();
/** true when the SHT31 is wanted AND its pins are free (not used by a relay). */
export const sensorWired = () => sensor && !pins.some(p => SENSOR_PINS.includes(p));
export const getSensorWanted = () => sensor;

/** 'wifi' | 'gateway' | 'node' */
export const getBoardKind = () => kind;
export const loraWired = () => kind !== 'wifi';
export const boardKindLocked = () => locked;

function applyKind(next) {
  if (next === kind) return false;
  const was = loraWired();
  kind = next;
  store(KIND_KEY, kind);
  if (!was && loraWired()) {
    wifiPins = pins;
    // the radio takes six GPIOs: keep a selection that doesn't touch them, otherwise use the LoRa defaults
    if (pins.some(isRadio)) pins = LORA_DEFAULT_RELAYS.slice(0, Math.max(1, pins.length));
  } else if (was && !loraWired() && wifiPins) {
    pins = wifiPins;
    wifiPins = null;
  }
  store(KEY, pins);
  return true;
}
/** Chosen by the user (flash tab, overview); ignored while a connected board decides. */
export function setBoardKind(next) { if (!locked && applyKind(next)) notify(); }
/** Follow a connected board; null when it is gone. */
export function lockBoardKind(next) {
  const wasLocked = locked;
  locked = !!next;
  if ((next && applyKind(next)) || wasLocked !== locked) notify();
}

export function setPins(next) {
  if (loraWired()) next = next.filter(g => !isRadio(g));
  if (next.join() === pins.join()) return;
  pins = next.slice();
  store(KEY, pins);
  notify();
}

export function setSensorWanted(on) {
  if (on === sensor) return;
  sensor = on;
  store(SENSOR_KEY, on);
  notify();
}

/** Calls fn now and on every change (pins, sensor or board kind). */
export function onPins(fn) {
  listeners.add(fn);
  fn(getPins());
}
