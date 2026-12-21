// Generates core/module_defs_port.cpp from the reference client's module/settings TSVs.
// The GRINCH spec's 44 modules keep their own defs (module_defs.cpp); every other reference
// module is added here with its original settings, tooltips and defaults. On top of that,
// a supplement pass appends every reference setting that the spec modules are missing,
// so a module's full setting set is always present regardless of its current mode.
// Usage: node tools/gen_port.js <reference-root>
const fs = require('fs');
const path = require('path');

const root = process.argv[2];
if (!root) { console.error('usage: node tools/gen_port.js <reference-root>'); process.exit(1); }
const modulesTsv = fs.readFileSync(path.join(root, 'src/main/resources/prestige_ui/modules.tsv'), 'utf8');
const settingsTsv = fs.readFileSync(path.join(root, 'src/main/resources/prestige_ui/settings.tsv'), 'utf8');

// reference display-name -> already covered by a GRINCH spec module (logic lives in the
// spec behavior; its settings are merged in via the supplement pass below)
const SKIP = new Set([
  'Aim Assist', 'Auto Clicker', 'Triggerbot', 'Reach', 'Backtrack', 'W Tap', 'Velocity',
  'Fake Lag', 'Sprint', 'Free Look', 'Name Tags', 'Item ESP', 'Trajectories', 'Chest Stealer',
  'Fast Place', 'Refill', 'Right Clicker', 'Auto Totem', 'Friends', 'Middle Click Friend',
  'Teams', 'Anti Bot', 'ESP', 'Two DESP', 'Fast Bridge', 'Auto Tool', 'Target Renderer',
  'Hud Editor', 'Storage ESP', 'Hit Fix', 'No Jump Delay',
]);

// reference display-name -> GRINCH spec module id (where kebab(name) is not our id)
const ALIAS = {
  'ESP': 'player-esp', 'Two DESP': 'player-esp', 'Target Renderer': 'target-indicator',
  'Hud Editor': 'hud', 'Fast Bridge': 'bridge-assist', 'W Tap': 'sprint-reset',
  'Hit Fix': 'hit-select', 'Auto Tool': 'auto-item', 'No Jump Delay': 'options',
  'Middle Click Friend': 'friends', 'Free Look': 'freelook', 'Storage ESP': 'block-esp',
};

// neutral defaults for string settings that shipped the reference client's name
const STR_DEF = { 'name-hider-custom-name': 'Player', 'streamer-mode-prefix': 'GRINCH' };

const CAT = {
  Combat: 'Combat', Visual: 'Visual', Movement: 'Movement', Misc: 'Utility', Mace: 'Combat', Spear: 'Combat',
};

function kebab(s) {
  return s.toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '');
}
function cppStr(s) {
  return '"' + String(s).replace(/\\/g, '\\\\').replace(/"/g, '\\"').replace(/\r?\n/g, ' ').trim() + '"';
}
function parseList(s) { // "[A,B,C]"
  if (!s) return [];
  const m = /^\[(.*)\]$/.exec(s.trim());
  if (!m) return [];
  return m[1].split(',').map(x => x.trim()).filter(Boolean);
}
function fnum(x) { // JS number -> valid C++ float literal
  if (x === undefined || x === null || isNaN(x)) x = 0;
  return Number.isInteger(x) ? x + '.0f' : x + 'f';
}
function floatStep(min, max, def) {
  const d = String(def).includes('.') ? 1 : 0;
  const span = (max || 100) - (min || 0);
  if (d === 0 && span <= 20 && (max % 1 === 0)) return [1, 0];
  if (span >= 100) return [1, Math.max(d, 0)];
  if (span >= 10) return [0.5, 1];
  return [0.05, 2];
}
function parseColor(s) { // "java.awt.Color[r=255,g=90,b=60]"
  const m = /r=(\d+),g=(\d+),b=(\d+)/.exec(s || '');
  if (!m) return 0xFFFFFFFF;
  return (0xFF000000 | (parseInt(m[1]) << 16) | (parseInt(m[2]) << 8) | parseInt(m[3])) >>> 0;
}
// same fuzzy label key as build/test/settings_parity2.pl
function fuzzy(s) {
  let k = kebab(s).replace(/-beta$/, '');
  return k.replace(/([a-z])s($|-)/g, '$1$2');
}

// ---- parse TSVs ----
const modules = [];
for (const line of modulesTsv.split(/\r?\n/).filter(Boolean)) {
  const [cat, name, desc] = line.split('\t');
  if (name === 'Self Destruct') continue;
  modules.push({ cat, name, desc: desc || '' });
}
const settingsByModule = new Map();
for (const line of settingsTsv.split(/\r?\n/).filter(Boolean)) {
  const f = line.split('\t');
  const [mod, key, label, tooltip] = f;
  if (!settingsByModule.has(mod)) settingsByModule.set(mod, []);
  settingsByModule.get(mod).push({ key, label, tooltip: tooltip || '', f });
}

// ---- existing spec modules: id -> label set, name -> id (from module_defs.cpp) ----
const specSrc = fs.readFileSync(path.join(__dirname, '..', 'core', 'module_defs.cpp'), 'utf8');
const specLabels = new Map(); // id -> Set(fuzzy label)
const specByName = new Map(); // display name -> id
{
  const re = /mm\.add\(Module\("([^"]+)",\s*"((?:[^"\\]|\\.)*)".*?Behavior::create\("[^"]+"\),\s*\{(.*?)\n\s*\}\)\);/gs;
  let m;
  while ((m = re.exec(specSrc)) !== null) {
    const set = new Set();
    const sre = /Setting::\w+\("[^"]+",\s*"((?:[^"\\]|\\.)*)"/g;
    let sm;
    while ((sm = sre.exec(m[3])) !== null) set.add(fuzzy(sm[1].replace(/\\(.)/g, '$1')));
    specLabels.set(m[1], set);
    specByName.set(m[2].replace(/\\(.)/g, '$1'), m[1]);
  }
}

// one emitted setting line (C++ expression) per reference row, split by type
function emitRows(id, rows, out, seenLabels) {
  for (const r of rows) {
    const f = r.f;
    const sid = `${id}-${kebab(r.label)}`;
    const tt = r.tooltip;
    switch (r.key) {
      case 'dM': {
        const def = (f[4] || 'false').trim() === 'true';
        if (seenLabels.has(fuzzy(r.label))) break;
        out.push(`  Setting::Bool(${cppStr(sid)}, ${cppStr(r.label)}, ${def}, ${cppStr(tt)}),`);
        seenLabels.add(fuzzy(r.label));
        break;
      }
      case 'dO': case 'dP': {
        const def = parseFloat(f[4]) || 0;
        const min = parseFloat(f[5]) || 0;
        const max = parseFloat(f[6] === undefined || f[6] === '' ? 100 : f[6]) || 100;
        const [step, dec] = floatStep(min, max, def);
        if (seenLabels.has(fuzzy(r.label))) break;
        out.push(`  Setting::Float(${cppStr(sid)}, ${cppStr(r.label)}, ${fnum(def)}, ${fnum(min)}, ${fnum(max)}, ${fnum(step)}, ${dec}, ${cppStr(tt)}),`);
        seenLabels.add(fuzzy(r.label));
        break;
      }
      case 'dQ': {
        const min = parseFloat(f[5]) || 0;
        const max = parseFloat(f[6] === undefined || f[6] === '' ? 1000 : f[6]) || 1000;
        const a = f[7] !== undefined && f[7] !== '' ? parseFloat(f[7]) : min;
        const b = f[8] !== undefined && f[8] !== '' ? parseFloat(f[8]) : max;
        const [step, dec] = floatStep(min, max, a);
        for (const [suffix, label, def] of [['-min', r.label + ' min', a], ['-max', r.label + ' max', b]]) {
          if (seenLabels.has(fuzzy(label))) continue;
          out.push(`  Setting::Float(${cppStr(sid + suffix)}, ${cppStr(label)}, ${fnum(def)}, ${fnum(min)}, ${fnum(max)}, ${fnum(step)}, ${dec}, ${cppStr(tt)}),`);
          seenLabels.add(fuzzy(label));
        }
        break;
      }
      case 'dR': {
        const opts = parseList(f[5]);
        if (opts.length < 1) break;
        const def = opts.indexOf((f[4] || '').trim());
        if (seenLabels.has(fuzzy(r.label))) break;
        out.push(`  Setting::Enum(${cppStr(sid)}, ${cppStr(r.label)}, {${opts.map(cppStr).join(',')}}, ${def < 0 ? 0 : def}, ${cppStr(tt)}),`);
        seenLabels.add(fuzzy(r.label));
        break;
      }
      case 'dL': {
        const def = parseInt(f[4]);
        if (seenLabels.has(fuzzy(r.label))) break;
        out.push(`  Setting::Key(${cppStr(sid)}, ${cppStr(r.label)}, ${isNaN(def) || def < 0 ? 0 : def}, ${cppStr(tt)}),`);
        seenLabels.add(fuzzy(r.label));
        break;
      }
      case 'dN': {
        if (seenLabels.has(fuzzy(r.label))) break;
        out.push(`  Setting::Color(${cppStr(sid)}, ${cppStr(r.label)}, 0x${parseColor(f[4]).toString(16).toUpperCase()}u, ${cppStr(tt)}),`);
        seenLabels.add(fuzzy(r.label));
        break;
      }
      case 'dT': {
        if (seenLabels.has(fuzzy(r.label))) break;
        const def = STR_DEF[sid] !== undefined ? STR_DEF[sid] : (f[4] || '');
        out.push(`  Setting::Str(${cppStr(sid)}, ${cppStr(r.label)}, ${cppStr(def)}, ${cppStr(tt)}),`);
        seenLabels.add(fuzzy(r.label));
        break;
      }
      case 'dS': {
        const opts = parseList(f[5]);
        const defs = parseList(f[6]).map(x => x === 'true');
        opts.forEach((o, i) => {
          const oid = `${sid}-${kebab(o)}`;
          const label = r.label + ': ' + o;
          if (seenLabels.has(fuzzy(label))) return;
          out.push(`  Setting::Bool(${cppStr(oid)}, ${cppStr(label)}, ${defs[i] !== undefined ? defs[i] : false}, ${i === 0 ? cppStr(tt) : '""'}),`);
          seenLabels.add(fuzzy(label));
        });
        break;
      }
    }
  }
}

// ---- emit: full modules ----
const out = [];
out.push('// GENERATED by tools/gen_port.js from the reference client\'s module/settings tables -- DO NOT EDIT.');
out.push('// Every reference module not already covered by a GRINCH spec module, with its original');
out.push('// settings (labels, defaults, ranges, tooltips). Behaviors live in modules/port_*.cpp.');
out.push('#include "core/module.h"');
out.push('#include "core/behaviors.h"');
out.push('');
out.push('namespace grinch {');
out.push('');
out.push('void register_port_modules(ModuleManager& mm) {');

let count = 0;
for (const m of modules) {
  if (SKIP.has(m.name)) continue;
  const cat = CAT[m.cat] || 'Utility';
  const id = kebab(m.name);
  const rows = settingsByModule.get(m.name) || [];
  count++;

  out.push(`  mm.add(Module(${cppStr(id)}, ${cppStr(m.name)}, ${cppStr(m.desc)}, Category::${cat}, Behavior::create(${cppStr(id)}), {`);
  emitRows(id, rows, out, new Set());
  out.push('  }));');
}

// ---- emit: supplement pass -- reference settings the spec modules are missing ----
out.push('');
out.push('  // Supplement: reference settings the built-in (spec) modules do not have.');
out.push('  // Appended at runtime so a module\'s full setting set is always present, whatever its mode.');
out.push('  auto add = [&mm](const char* mod, Setting s) {');
out.push('    Module* m = mm.byId(mod);');
out.push('    if (m && !m->find(s.id.c_str())) m->settings.push_back(std::move(s));');
out.push('  };');
let supp = 0;
for (const m of modules) {
  if (!SKIP.has(m.name)) continue;
  const id = ALIAS[m.name] || specByName.get(m.name) || kebab(m.name);
  const existing = specLabels.get(id);
  if (!existing) { console.error(`supplement: no spec module '${id}' for '${m.name}'`); continue; }
  const rows = settingsByModule.get(m.name) || [];
  const lines = [];
  const seen = new Set(existing); // start from the spec module's labels
  emitRows(id, rows, lines, seen);
  specLabels.set(id, seen); // persist for the next module aliased onto the same id
  if (lines.length) {
    out.push(`  // ${m.name}:`);
    for (const l of lines) out.push(`  add(${cppStr(id)}, ${l.trim().replace(/,$/, '')});`);
    supp += lines.length;
  }
}

out.push('}');
out.push('} // namespace grinch');
out.push('');

fs.writeFileSync(path.join(__dirname, '..', 'core', 'module_defs_port.cpp'), out.join('\n'));
console.log(`wrote ${count} modules, ${supp} supplemental settings`);
