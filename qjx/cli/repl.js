// The interactive mode of qjs. It becomes bytecode in the build and gets the engine's version; it uses std, os and bjson from the global object.
((version, lang) => {
"use strict";
const { std, os } = globalThis, tty = os.isatty(0) && os.isatty(1), out = std.out, color = (n, s) => tty ? `\x1b[${n}m${s}\x1b[0m` : s;
const keep = { ownKeys: Reflect.ownKeys, desc: Object.getOwnPropertyDescriptor, proto: Object.getPrototypeOf, tag: Object.prototype.toString, json: JSON.stringify };

// --- showing a value ---
const name = k => typeof k === "symbol" ? `[${String(k)}]` : /^[\p{ID_Start}$_][\p{ID_Continue}$]*$/u.test(k) ? k : keep.json(k);
function show(v, depth = 0, seen = []) {
  switch (typeof v) {
    case "string": return color(32, keep.json(v));
    case "number": return color(33, Object.is(v, -0) ? "-0" : String(v));
    case "bigint": return color(33, v + "n");
    case "boolean": return color(33, String(v));
    case "undefined": return color(90, "undefined");
    case "symbol": return color(32, String(v));
  }
  if (v === null) return color(1, "null");
  if (seen.includes(v)) return color(36, "[Circular]");
  try { return object(v, depth, [...seen, v]); } catch (e) { return keep.tag.call(v); }
}
function object(v, depth, seen) {
  const kind = keep.tag.call(v).slice(8, -1), p = keep.proto(v), cls = p === null ? "[null prototype]" : typeof p.constructor === "function" && p.constructor.name || kind;
  const sub = x => show(x, depth + 1, seen), items = []; let open = "{", close = "}", head = cls === "Object" ? "" : cls + " ", keys = keep.ownKeys(v);
  if (typeof v === "function") { head = color(36, `[${/^class\b/.test(Function.prototype.toString.call(v)) ? "class" : cls} ${v.name || "(anonymous)"}]`); keys = keys.filter(k => !["length", "name", "prototype", "arguments", "caller"].includes(k)); if (!keys.length) return head; head += " "; }
  else if (Error.isError(v)) { const s = v.stack === undefined ? "" : String(v.stack).trimEnd(), t = String(v); head = s === t || s.startsWith(t + "\n") ? s : t + (s ? "\n" + s : ""); keys = keys.filter(k => !["message", "stack"].includes(k)); if (!keys.length) return head; head += " "; }
  else if (v instanceof Date) return color(35, isNaN(v) ? "Invalid Date" : v.toISOString());
  else if (v instanceof RegExp) return color(31, String(v));
  else if (/^(Timeout|Immediate)$/.test(kind) && typeof v.label === "function") return color(36, v.label());
  else if (v instanceof Promise) { head = "Promise "; }
  else if (/^(Number|String|Boolean|BigInt|Symbol)$/.test(kind) && typeof v.valueOf() !== "object") return color(36, `[${kind}: ${show(v.valueOf())}]`);
  else if (globalThis.Temporal && /^Temporal\./.test(kind)) return `${kind} ${color(35, String(v))}`;
  if (depth > 2) return color(36, Array.isArray(v) ? "[Array]" : `[${cls}]`);
  const list = Array.isArray(v) || ArrayBuffer.isView(v) && !(v instanceof DataView);
  if (list) {
    open = "["; close = "]"; head = cls === "Array" ? "" : `${cls}(${v.length}) `;
    for (let i = 0, hole = 0; i < v.length && items.length < 100; i++) {
      if (i in v) items.push(sub(v[i])); else { hole++; if (!(i + 1 in v)) { while (i + 1 < v.length && !(i + 1 in v)) { i++; hole++; } items.push(color(90, `<${hole} empty>`)); hole = 0; } }
    }
    if (v.length > 100) items.push(`... ${v.length - 100} more`);
    keys = keys.filter(k => k !== "length" && !(typeof k === "string" && /^\d+$/.test(k)));
  }
  else if (v instanceof Map) { head = `Map(${v.size}) `; for (const [k, x] of v) items.push(`${sub(k)} => ${sub(x)}`); }
  else if (v instanceof Set) { head = `Set(${v.size}) `; for (const x of v) items.push(sub(x)); }
  else if (/ArrayBuffer$/.test(kind)) head = `${kind}(${v.byteLength}) `;
  for (const k of keys) {
    if (items.length > 100) { items.push("..."); break; }
    const d = keep.desc(v, k); if (!d || !d.enumerable) continue;
    items.push(`${name(k)}: ${"value" in d ? sub(d.value) : color(36, d.get ? d.set ? "[Getter/Setter]" : "[Getter]" : "[Setter]")}`);
  }
  if (!items.length) return head + open + close;
  const plain = items.join(", "), pad = "  ".repeat(depth + 1);
  return plain.replace(/\x1b\[\d+m/g, "").length + depth * 2 < 72 && !plain.includes("\n") ? list ? `${head}[ ${plain} ]` : `${head}{ ${plain} }` : `${head}${open}\n${pad}${items.join(",\n" + pad)}\n${"  ".repeat(depth)}${close}`;
}

// --- avaliar ---
const opt = { backtrace_barrier: true, async: true };
const compiles = s => { try { std.evalScript(s, { ...opt, compile_only: true }); return true; } catch (e) { return e; } };
// Does the snippet end in the middle? Counts what was left open, skipping strings, comments and regular expressions.
function open_ended(s) {
  const st = []; let prev = "", i = 0;
  while (i < s.length) {
    const c = s[i], t = s.slice(i, i + 2);
    if (st.at(-1) === "`") { if (c === "\\") i += 2; else if (t === "${") { st.push("${"); i += 2; prev = "("; } else { if (c === "`") { st.pop(); prev = "a"; } i++; } continue; }
    if (t === "//") { i = s.indexOf("\n", i); if (i < 0) break; continue; }
    if (t === "/*") { i = s.indexOf("*/", i + 2); if (i < 0) return true; i += 2; continue; }
    if (c === '"' || c === "'") { for (i++; i < s.length && s[i] !== c; i++) { if (s[i] === "\\") i++; else if (s[i] === "\n") return false; } if (i >= s.length) return false; i++; prev = "a"; continue; }
    if (c === "/" && !/[\w$)\]}]/.test(prev)) { for (let set = false, k = i + 1; ; k++) { if (k >= s.length || s[k] === "\n") return false; if (s[k] === "\\") k++; else if (s[k] === "[") set = true; else if (s[k] === "]") set = false; else if (s[k] === "/" && !set) { i = k + 1; break; } } prev = "a"; continue; }
    if (c === "`") st.push("`"); else if ("([{".includes(c)) st.push(c); else if (")]}".includes(c)) { if (!st.length) return false; st.pop(); }
    if (!/\s/.test(c)) prev = c;
    i++;
  }
  return st.length > 0 || /(=>|[=+\-*%&|^?:,.<]|\b(in|of|instanceof|else|new|typeof|await))\s*$/.test(s) && !/(\+\+|--)\s*$/.test(s);
}
// With --jsx: the automatic runtime needs a module, and here everything is a script.
const JSX = "/** @jsxRuntime classic @jsx __jsx @jsxFrag __jsxFragment */";
function jsx(src) {
  const e = compiles(src); if (e === true || !/automatic JSX/.test(e.message)) return src;
  if (!globalThis.__jsx) {
    const h = (type, config, ...c) => { const props = {}; let key = null; for (const k of keep.ownKeys(config ?? {})) if (k !== "key") props[k] = config[k]; else if (config.key !== undefined) key = "" + config.key; if (c.length) props.children = c.length === 1 ? c[0] : c; return { type, key, props }; };
    Object.defineProperties(globalThis, { __jsx: { value: h }, __jsxFragment: { value: Symbol.for("react.fragment") } });
  }
  return JSX + src;
}
const unfinished = s => { const e = compiles(jsx(s)); return e !== true && (/^unterminated JSX/.test(e.message) || open_ended(s)); };
async function run(src) {
  let code = src = jsx(src);
  if (/^\s*\{/.test(src) && !/;\s*$/.test(src) && compiles(`(${src}\n)`) === true) code = `(${src}\n)`;   // { a: 1 } is an object, not a block
  try {
    const r = await std.evalScript(code, opt), v = r.value;
    globalThis._ = v; if (v !== undefined) out.puts(show(v) + "\n");
  } catch (e) { out.puts(color(31, "Uncaught ") + show(e) + "\n"); }
  out.flush();
}
const commands = {
  help: () => out.puts(".help        this list\n.load FILE   run a script here (.ts and .jsx too)\n.exit        leave (Ctrl-D too)\n_            the last result\nstd, os and bjson are available; await works.\n"),
  load: async f => { const s = std.loadFile(f); if (s === null) { out.puts(`cannot read ${f}\n`); return; } const old = lang(f); try { await run(s); } finally { lang(old); } },
  exit: () => std.exit(0),
};
let pending = "";
async function line(s) {   // returns whether the rest is missing
  const c = !pending && /^\s*\.(\w+)\s*(.*?)\s*$/.exec(s);
  if (c && Object.hasOwn(commands, c[1])) { await commands[c[1]](c[2]); out.flush(); return false; }
  const all = pending ? pending + "\n" + s : s;
  if (!all.trim()) return false;
  if (unfinished(all)) {   // a blank line does not end it, as in Bun; Ctrl-C abandons the block
    pending = all; return true; }
  pending = ""; await run(all); return false;
}

// --- input that is not a console: line by line, without a prompt ---
if (!tty) return (async () => { for (let s; (s = std.in.getline()) !== null;) await line(s); if (pending) { const s = pending; pending = ""; await run(s); } })();

// --- line editor ---
out.puts(`QuickJS-ng ${version} (qjs) - .help for help\n`);
os.ttySetRaw(0);
const wide = c => /\p{M}/u.test(c) ? 0 : /[\u1100-\u115f\u2e80-\ua4cf\uac00-\ud7a3\uf900-\ufaff\ufe30-\ufe6f\uff00-\uff60\uffe0-\uffe6]|\p{Emoji_Presentation}/u.test(c) ? 2 : 1;
const history = []; let buf = [], at = 0, row = 0, h = 0, saved = "", busy = false, prompt = "> ", bytes = [], queue = [], esc = "";
const place = n => { const w = os.ttyGetWinSize(1)?.[0] ?? 80; let x = prompt.length, y = 0; for (let i = 0; i < n; i++) { const k = wide(buf[i]); if (x + k > w) { x = 0; y++; } x += k; if (x >= w) { x = 0; y++; } } return [x, y]; };
function draw() {
  const [x, y] = place(at), [ex, ey] = place(buf.length);
  let s = (row ? `\x1b[${row}A` : "") + `\r\x1b[J${color(36, prompt)}${buf.join("")}`;
  if (ex === 0 && ey) s += " \r";
  if (ey > y) s += `\x1b[${ey - y}A`;
  s += "\r" + (x ? `\x1b[${x}C` : ""); row = y; out.puts(s); out.flush();
}
const set = s => { buf = [...s]; at = buf.length; };
const word = d => { let i = at; if (d < 0) { while (i && !/[\w$]/.test(buf[i - 1])) i--; while (i && /[\w$]/.test(buf[i - 1])) i--; } else { while (i < buf.length && !/[\w$]/.test(buf[i])) i++; while (i < buf.length && /[\w$]/.test(buf[i])) i++; } return i; };
function complete() {
  const m = /((?:[\w$]+\.)*)([\w$]*)$/.exec(buf.slice(0, at).join("")), found = new Set(); let o = globalThis;
  try { for (const k of m[1].split(".").slice(0, -1)) { const d = (function f(x) { return x == null ? undefined : keep.desc(x, k) ?? f(keep.proto(Object(x))); })(Object(o)); if (!d || !("value" in d) && o !== globalThis) return; o = "value" in d ? d.value : o[k]; if (o == null) return; } } catch { return; }   // without triggering getters
  for (let x = Object(o); x; x = keep.proto(x)) for (const k of keep.ownKeys(x)) if (typeof k === "string" && k.startsWith(m[2]) && /^[A-Za-z_$][\w$]*$/.test(k)) found.add(k);
  const all = [...found].sort(); if (!all.length) return;
  let common = all[0]; for (const k of all) while (!k.startsWith(common)) common = common.slice(0, -1);
  const add = [...common.slice(m[2].length)]; buf.splice(at, 0, ...add); at += add.length;
  if (all.length > 1 && !add.length) { const shown = all.slice(0, 100).join("  ") + (all.length > 100 ? "  ..." : ""); at = buf.length; draw(); out.puts("\r\n" + shown + "\r\n"); row = 0; }
}
async function enter() {
  const s = buf.join(""); at = buf.length; draw(); out.puts("\r\n"); row = 0; buf = []; at = 0;
  if (s.trim() && history.at(-1) !== s) history.push(s); h = history.length;
  busy = true; let more = false; try { more = await line(s); } finally { busy = false; }
  prompt = more ? "... " : "> "; draw(); while (queue.length && !busy) key(queue.shift());
}
const leave = () => { out.puts("\r\n"); out.flush(); std.exit(0); };
const move = d => { if (h + d < 0 || h + d > history.length) return; if (h === history.length) saved = buf.join(""); h += d; set(h === history.length ? saved : history[h]); };
const keys = {
  "\x01": () => { at = 0; }, "\x05": () => { at = buf.length; }, "\x02": () => { at && at--; }, "\x06": () => { at < buf.length && at++; }, "\x10": () => move(-1), "\x0e": () => move(1),
  "\x7f": () => { if (at) buf.splice(--at, 1); }, "\x0b": () => { buf.length = at; }, "\x15": () => { buf.splice(0, at); at = 0; }, "\x17": () => { const i = word(-1); buf.splice(i, at - i); at = i; }, "\t": complete,
  "\x0c": () => { out.puts("\x1b[H\x1b[2J"); row = 0; }, "\x03": () => { if (!buf.length && !pending) return leave(); at = buf.length; draw(); out.puts("^C\r\n"); row = 0; pending = ""; prompt = "> "; set(""); h = history.length; }, "\x04": () => { if (!buf.length) leave(); buf.splice(at, 1); },
  "[A": () => move(-1), "[B": () => move(1), "[C": () => { at < buf.length && at++; }, "[D": () => { at && at--; }, "[H": () => { at = 0; }, "[F": () => { at = buf.length; }, "[1~": () => { at = 0; }, "[4~": () => { at = buf.length; }, "[3~": () => { buf.splice(at, 1); }, "[1;5C": () => { at = word(1); }, "[1;5D": () => { at = word(-1); },
};
keys["\b"] = keys["\x7f"]; keys["OA"] = keys["[A"]; keys["OB"] = keys["[B"]; keys["OC"] = keys["[C"]; keys["OD"] = keys["[D"]; keys["OH"] = keys["[H"]; keys["OF"] = keys["[F"];
function key(k) {
  if (busy) { queue.push(k); return; }
  if (k === "\r" || k === "\n") { enter(); return; }
  if (Object.hasOwn(keys, k)) keys[k](); else if (k >= " " && !/^[[O]./.test(k)) { buf.splice(at, 0, k); at++; } else return;
  if (!queue.length) draw();
}
function byte(b) {
  if (esc) {   // special key sequence
    if (b === 27) { esc = "\x1b"; return; }
    esc += String.fromCharCode(b); if (esc.length === 2 && /[[O]$/.test(esc) || esc.length > 2 && !(b >= 0x40 && b <= 0x7e)) return;
    const k = esc.slice(1); esc = ""; if (k.length > 1) key(k); return;
  }
  if (b === 27) { esc = "\x1b"; return; }
  if (b < 0x80) { bytes = []; key(String.fromCharCode(b)); return; }
  bytes.push(b); const n = bytes[0] >= 0xf0 ? 4 : bytes[0] >= 0xe0 ? 3 : 2;
  if (bytes.length === n) { const s = decodeURIComponent(bytes.map(x => "%" + x.toString(16)).join("")); bytes = []; key(s); }
}
const raw = new Uint8Array(4096);
os.setReadHandler(0, () => { const n = os.read(0, raw.buffer, 0, raw.length); if (n <= 0) leave(); for (let i = 0; i < n; i++) { try { byte(raw[i]); } catch { bytes = []; esc = ""; } } });
draw();
})
