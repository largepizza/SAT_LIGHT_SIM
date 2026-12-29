// The phone's fingers, attitude sensor, keyboard and Back button, for src/Phone.cpp (docs: web/MOBILE.md "Touch and the
// gyroscope"). The page's listeners run before GLFW's, which would turn the first finger into a mouse; the app takes what has
// arrived once a frame.
#include "../../src/PhoneInput.h"
#include <emscripten/em_js.h>

// Is a finger the way in? Module.phone (set by the page before the app starts) or ?phone=1 | 0 decide, else the browser.
EM_JS(int, vkw_phone_init, (), {
  const q = new URLSearchParams(location.search), M = Module;
  const on = M.phone ?? (q.has('phone') ? q.get('phone') !== '0' : matchMedia('(pointer: coarse)').matches && navigator.maxTouchPoints > 0);
  if (!on) return 0;
  const c = M.canvas, p = M.phoneIn = { ev: [], down: new Map(), cur: null, typed: [], back: 0, insets: [0, 0, 0, 0], changed: true };
  // ── The page keeps still: no zoom, no pull to refresh, no selection, no long-press menu ──
  const css = document.createElement('style');
  css.textContent = `html, body, canvas { touch-action: none; overscroll-behavior: none; -webkit-user-select: none; user-select: none;
      -webkit-touch-callout: none; -webkit-tap-highlight-color: transparent; }
    div#phoneInsets { position: fixed; visibility: hidden; pointer-events: none; padding: env(safe-area-inset-top, 0px) env(safe-area-inset-right, 0px) env(safe-area-inset-bottom, 0px) env(safe-area-inset-left, 0px); }
    input#phoneKeys { position: fixed; left: 0; bottom: 0; width: 1px; height: 1px; border: 0; padding: 0; opacity: 0; font-size: 16px; pointer-events: none; }
    div#phoneBack { position: fixed; left: 50%; bottom: 14%; transform: translateX(-50%); padding: 10px 18px; border-radius: 8px; white-space: nowrap;
      color: #eef2fa; background: rgba(10, 14, 22, .85); font: 15px/1.4 system-ui, sans-serif; pointer-events: none; }`;
  document.head.append(css);
  for (const k of ['contextmenu', 'selectstart', 'gesturestart', 'dragstart']) addEventListener(k, e => { if (e.target !== p.keys) e.preventDefault(); }, { capture: true, passive: false });
  // ── Fingers ──
  const kinds = { touchstart: 0, touchmove: 1, touchend: 2, touchcancel: 3 };
  for (const k in kinds) addEventListener(k, e => {
    if (e.target !== c) return;
    const r = c.getBoundingClientRect(), sx = c.width / (r.width || 1), sy = c.height / (r.height || 1);
    // (a finger whose end the page was never told, say behind a system dialog, is not among the event's any more)
    if (!kinds[k]) for (const [id, w] of p.down) if (![...e.touches].some(t => (t.identifier | 0) === id)) p.down.delete(id), p.ev.push([3, id, ...w, e.timeStamp]);
    for (const t of e.changedTouches) {
      const id = t.identifier | 0, w = [(t.clientX - r.left) * sx, (t.clientY - r.top) * sy];
      if (kinds[k] < 2) p.down.set(id, w); else p.down.delete(id);
      p.ev.push([kinds[k], id, ...w, e.timeStamp]);
    }
    // (a finger's end goes on to the others: sound starts from it; GLFW follows no finger whose start it never saw)
    if (kinds[k] < 2) e.stopImmediatePropagation();
    if (e.cancelable) e.preventDefault();
    if (k === 'touchend') p.tapped();
  }, { capture: true, passive: false });
  addEventListener('blur', () => { p.down.clear(); p.ev.push([4]); });       // (the system took the screen: every finger is gone)
  document.addEventListener('visibilitychange', () => { if (document.hidden) p.down.clear(), p.ev.push([4]); });
  // ── The screen's edges, and the keyboard over its lower part ──
  const probe = document.createElement('div');
  probe.id = 'phoneInsets';
  document.body.append(probe);
  p.measure = () => {
    const s = getComputedStyle(probe), k = c.height / (c.clientHeight || 1), v = window.visualViewport;
    const px = n => parseFloat(s[n]) || 0, keys = v && document.activeElement === p.keys ? Math.max(0, innerHeight - v.height - v.offsetTop) : 0;
    p.insets = [px('paddingLeft'), px('paddingTop'), px('paddingRight'), Math.max(px('paddingBottom'), keys)].map(x => x * k);
    p.changed = true;
  };
  const later = () => { p.measure(); setTimeout(p.measure, 300); };
  addEventListener('resize', later);
  window.visualViewport?.addEventListener('resize', later);
  screen.orientation?.addEventListener?.('change', later);
  later();
  // ── The attitude sensor ──
  // `deviceorientationabsolute` has the compass in it (Chrome on Android). Safari has the other event with a compass heading
  // beside it, that of the phone's top edge: right while the phone lies flat enough, so it corrects the angle only then.
  p.gyro = { on: false, asked: false, since: 0, abs: -1e9, off: null, now: null };
  const g = p.gyro, turned = () => screen.orientation?.angle ?? ((window.orientation || 0) + 360) % 360, wrap = a => ((a + 540) % 360 + 360) % 360 - 180;
  g.absolute = e => { if (e.alpha === null) return; g.abs = performance.now(); g.now = [e.alpha, e.beta, e.gamma, 1]; };
  g.relative = e => {
    const t = performance.now();
    if (e.alpha === null || t - g.abs < 1000 || (g.abs < 0 && 'ondeviceorientationabsolute' in window && t - g.since < 700)) return;
    if (e.webkitCompassHeading >= 0 && !(e.webkitCompassAccuracy < 0) && e.beta > -30 && e.beta < 60 && Math.abs(e.gamma) < 40) {
      const o = wrap(360 - e.webkitCompassHeading - e.alpha);
      g.off = g.off === null ? o : g.off + wrap(o - g.off) * 0.03;
    }
    g.now = [e.alpha + (g.off || 0), e.beta, e.gamma, g.off !== null || e.absolute ? 1 : 0];
  };
  g.listen = f => { window[f]('deviceorientationabsolute', g.absolute); window[f]('deviceorientation', g.relative); };
  g.set = on => {
    if (on && !g.on) {
      if (!('DeviceOrientationEvent' in window)) return 0;
      g.on = true; g.since = performance.now(); g.abs = -1e9; g.now = null;
      const ask = DeviceOrientationEvent.requestPermission;       // (iOS: from a tap. This one is a frame old: p.tapped asks again)
      g.asked = !ask;
      if (ask) g.ask = () => ask.call(DeviceOrientationEvent).then(r => { g.asked = true; if (r !== 'granted') g.refused = true; else g.listen('removeEventListener'), g.listen('addEventListener'); }).catch(() => {}), g.ask();
      g.listen('addEventListener');
    }
    if (!on && g.on) g.on = false, g.now = null, g.listen('removeEventListener');
    return g.refused ? 0 : 1;
  };
  // ── The keyboard: a hidden field takes the typing, the app gets what changed in it ──
  const keys = p.keys = document.createElement('input');
  keys.id = 'phoneKeys';
  for (const [k, v] of Object.entries({ type: 'text', autocomplete: 'off', autocorrect: 'off', autocapitalize: 'off', spellcheck: 'false', enterkeyhint: 'done', 'aria-hidden': 'true', tabindex: '-1' })) keys.setAttribute(k, v);
  document.body.append(keys);
  const FILL = '........';                 // (something to delete, so that Backspace is noticed)
  let had = keys.value = FILL;
  keys.addEventListener('input', () => {
    const v = keys.value; let n = 0;
    while (n < v.length && n < had.length && v[n] === had[n]) n++;
    for (let i = had.length; i > n; i--) p.typed.push(-259);
    for (const ch of v.slice(n)) p.typed.push(ch.codePointAt(0));
    had = v;
    if (v.length < 2 || v.length > 200) had = keys.value = FILL;
  });
  for (const k of ['keydown', 'keyup', 'keypress']) addEventListener(k, e => {
    if (e.target !== keys) return;
    e.stopImmediatePropagation();           // (GLFW must not see the same key too)
    if (k === 'keydown' && e.key === 'Enter' && !e.isComposing) e.preventDefault(), p.typed.push(-257);
  }, true);
  p.keyboard = on => {
    if (on) had = keys.value = FILL, keys.focus({ preventScroll: true });
    else if (document.activeElement === keys) keys.blur(), c.focus({ preventScroll: true });
    later();
  };
  // ── Back: closes what is open in the app; only with nothing left to close does the next press leave the page ──
  let armed = false, note = null, watch = null;
  const pressed = () => { p.back++; };
  const arm = () => {
    if (armed) return;
    armed = true;
    if (window.CloseWatcher) { p.watch = watch = new CloseWatcher(); watch.onclose = () => { armed = false; pressed(); }; }
    else if (!history.state?.sat) history.pushState({ sat: 1 }, "");
  };
  addEventListener('popstate', e => { if (!window.CloseWatcher && !e.state?.sat) armed = false, pressed(); });
  p.backDone = handled => {
    if (handled) { if (window.CloseWatcher) arm(); else armed = true, history.go(1); return; }
    note ||= Object.assign(document.createElement('div'), { id: 'phoneBack', textContent: 'Back once more to leave' });
    document.body.append(note);
    setTimeout(() => { note.remove(); arm(); }, 3000);
  };
  p.tapped = () => { if (!note?.isConnected) arm(); if (g.on && !g.asked) g.ask(); };
  return 1;
});
EM_JS(double, vkw_phone_density, (), { const c = Module.canvas; return c.width / (c.clientWidth || c.width / devicePixelRatio || 1); });
EM_JS(int, vkw_phone_insets, (), { const p = Module.phoneIn, was = p.changed; p.changed = false; return was ? 1 : 0; });
EM_JS(double, vkw_phone_inset, (int i), { return Module.phoneIn.insets[i]; });
EM_JS(void, vkw_phone_measure, (), { Module.phoneIn.measure(); });
// The next event: its kind (0-3 as phone::Event, 4: all fingers gone) or -1; its fields then come from vkw_phone_field.
EM_JS(int, vkw_phone_next, (), { const p = Module.phoneIn; p.cur = p.ev.shift(); return p.cur ? p.cur[0] : -1; });
EM_JS(double, vkw_phone_field, (int i), { const e = Module.phoneIn.cur; return i === 4 ? Math.max(0, (performance.now() - e[4]) / 1000) : e[i]; });
EM_JS(int, vkw_phone_tilt, (), { const g = Module.phoneIn.gyro; return g.now ? 1 + g.now[3] : 0; });
EM_JS(double, vkw_phone_angle, (int i), { const g = Module.phoneIn.gyro; return i < 3 ? g.now[i] : screen.orientation?.angle ?? ((window.orientation || 0) + 360) % 360; });
EM_JS(int, vkw_phone_gyro, (int on), { return Module.phoneIn.gyro.set(!!on); });
EM_JS(int, vkw_phone_gyro_pending, (), { const g = Module.phoneIn.gyro; return g.on && !g.asked && !g.refused ? 1 : 0; });
EM_JS(void, vkw_phone_keyboard, (int on), { Module.phoneIn.keyboard(!!on); });
EM_JS(void, vkw_phone_buzz, (int ms), { navigator.vibrate?.(ms); });
EM_JS(int, vkw_phone_back, (), { const p = Module.phoneIn, b = p.back; p.back = 0; return b ? 1 : 0; });
EM_JS(void, vkw_phone_back_done, (int handled), { Module.phoneIn.backDone(!!handled); });
EM_JS(int, vkw_phone_typed, (), { return Module.phoneIn.typed.shift() || 0; });

static int g_active = -1;
static float g_density = 1.f, g_insets[4] = {};
extern "C" {
int webPhoneActive()
{
    if (g_active < 0) { g_active = vkw_phone_init(); if (g_active) g_density = (float)vkw_phone_density(); }
    return g_active;
}
float webPhoneDensity() { return g_density; }        // (asked for every quad of the UI: looked up once a frame)
void webPhoneInsets(float *v) { for (int i = 0; i < 4; ++i) v[i] = g_insets[i]; }
void webPhonePoll()
{
    if (!webPhoneActive()) return;
    const float d = (float)vkw_phone_density();
    if (d != g_density) { g_density = d; vkw_phone_measure(); }
    if (vkw_phone_insets()) for (int i = 0; i < 4; ++i) g_insets[i] = (float)vkw_phone_inset(i);
    for (int k; (k = vkw_phone_next()) >= 0;)
    {
        if (k == 4) { for (const phone::Touch &t : phone::touches()) phone::push({phone::Event::Cancel, t.id, t.pos, phone::clock()}); continue; }
        phone::push({(phone::Event::Kind)k, (int)vkw_phone_field(1), {(float)vkw_phone_field(2), (float)vkw_phone_field(3)}, phone::clock() - vkw_phone_field(4)});
    }
    if (const int t = vkw_phone_tilt()) phone::feedAttitude(vkw_phone_angle(0), vkw_phone_angle(1), vkw_phone_angle(2), vkw_phone_angle(3), t == 2);
    else phone::dropAttitude();
}
int webPhoneGyro(int on) { return webPhoneActive() ? vkw_phone_gyro(on) : 0; }
int webPhoneGyroPending() { return webPhoneActive() ? vkw_phone_gyro_pending() : 0; }
void webPhoneKeyboard(int on) { if (webPhoneActive()) vkw_phone_keyboard(on); }
void webPhoneBuzz(int ms) { vkw_phone_buzz(ms); }
int webPhoneBack() { return webPhoneActive() ? vkw_phone_back() : 0; }
void webPhoneBackHandled(int h) { vkw_phone_back_done(h); }
int webPhoneTyped() { return webPhoneActive() ? vkw_phone_typed() : 0; }
}
