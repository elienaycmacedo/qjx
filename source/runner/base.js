// Console and timers in the Bun 1.5.0 format: qjs calls it without hooks. N brings what is native.
(function (N, G, hooks) {
"use strict";
const alone = !hooks; if (alone) delete Error.prototype.stack;   // it is a property of each error, as in Bun
 hooks ??= { buffers: { isBuffer: () => false }, modules: { isModuleObject: () => false } };
// The bytes of a view. A detached DataView, or one out of bounds after a resize, counts as empty: on it, byteLength and byteOffset throw.
// Like raw, but rejects a DataView outside its buffer and, with strict, any view of a transferred buffer.
N.sound = (v, strict) => { try { v.byteLength; } catch { throw new TypeError("Underlying ArrayBuffer has been detached from the view or out-of-bounds"); } if (strict && v.buffer.detached) throw new TypeError("Buffer is detached"); return N.raw(v); };
N.raw = v => { let at = 0, n = 0; if (v.buffer.detached) return new Uint8Array(0); try { n = v.byteLength; at = v.byteOffset; } catch { return new Uint8Array(0); } return new Uint8Array(v.buffer, at, n); };
const own = { inspect: v => { const f = new Fmt(false); f.indent = 0; f.value(v, true); return f.out; } }; own.inspect.custom = Symbol.for("nodejs.util.inspect.custom"); own.inspect.defaultOptions = { depth: 2, colors: false };
const { now, classOf, proxyTarget, promiseState } = N;
const getProto = Object.getPrototypeOf, getDesc = Object.getOwnPropertyDescriptor, ownKeys = Reflect.ownKeys;
const { stringify } = JSON, fnText = Function.prototype.toString, errText = Error.prototype.toString;
// Bun writes \u001B in 8-bit strings and \u001b in 16-bit ones.
const quoteText = s => { const q = stringify(s); return q.includes("\\u00") && !/[^\0-\xff]/.test(s) ? q.replace(/\\(?:u00(..)|.)/g, (m, x) => x ? "\\u00" + x.toUpperCase() : m) : q; };
const mapForEach = Map.prototype.forEach, setForEach = Set.prototype.forEach, dateIso = Date.prototype.toISOString, reText = RegExp.prototype.toString;
const describe = getDesc(Symbol.prototype, "description").get;
const defProp = Object.defineProperty, append = (a, v) => { defProp(a, a.length, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); };   // push would call setters that the program put on Array.prototype
const apply = Reflect.apply, objProto = Object.prototype, MAX = 80;
const IDENT = /^[A-Za-z_$][\w$]*$/;
const TYPED = /^(?:(?:Big)?(?:Int|Uint)\d+|Uint8Clamped|Float\d+)Array$/;
const wellFormed = String.prototype.toWellFormed, repeat = String.prototype.repeat;   // kept: the program may delete the prototype's ones
const write = (fd, s) => { N.testHead?.(); N.write(fd, apply(wellFormed, s, [])); };   // a lone surrogate becomes U+FFFD, as in Bun
const symText = s => `Symbol(${apply(describe, s, []) ?? ""})`;
const sameValue = Object.is, CUSTOM = Symbol.for("nodejs.util.inspect.custom"), { DOMException } = G;

// The console prints in color on a terminal; FORCE_COLOR and NO_COLOR take precedence. The environment the program started with applies, as in Bun: changing process.env later does not count.
const paints = { __proto__: null }; const painted = N.painted = fd => paints[fd] ??= (() => { G.process; const { FORCE_COLOR: f, NO_COLOR: no, TERM: t } = N.firstEnv ?? {}; return f !== undefined ? f !== "0" && f !== "false" : !no && t !== "dumb" && N.isTTY(fd); })();
const dye = (code, s) => `\x1b[0m\x1b[${code}m${s}\x1b[0m`;
// A source line in color, in the window of an error
const WORDS = {}; for (const [c, l] of [[35, "async await break case catch class const continue debugger default do else export extends finally for function if import in instanceof let new return static super switch throw try typeof var void while with yield"], [33, "null undefined true false this"], [31, "delete"], [34, "as type interface enum declare namespace abstract private public protected readonly implements"]]) for (const w of l.split(" ")) WORDS[w] = c;
const TOKEN = /(\/\/.*|\/\*[^]*?(?:\*\/|$))|("(?:\\.|[^"\\])*"?|'(?:\\.|[^'\\])*'?)|(`)|(\.[A-Za-z_$][\w$]*(?=\())|((?<=[.#])[\w$]+)|((?<![\w$])\d[\w.]*)|([A-Za-z_$][\w$]*)|(;)|([^])/g;
const paintLine = t => {
  let r = "", fresh = false, m; TOKEN.lastIndex = 0;
  while (m = TOKEN.exec(t)) {
    const [s, note, text, tick, call, , digit, word, end] = m, now = fresh; fresh = false;
    if (note) r += dye(2, s); else if (text) r += dye(32, s); else if (call) r += "\x1b[0m\x1b[3m" + `\x1b[1m${s}\x1b[0m`; else if (digit) r += dye(33, s); else if (end) r += dye(2, s);
    else if (word) { const c = Object.hasOwn(WORDS, s) && WORDS[s]; fresh = s === "new"; r += c ? dye(c, s) : now && t[TOKEN.lastIndex] === "(" ? dye(1, s) : s; }
    else if (tick) {   // a template: the text in green, with ${...} painted inside
      let i = m.index + 1, from = m.index; for (; i < t.length && t[i] !== "`"; i++) {
        if (t[i] === "\\") i++; else if (t[i] === "$" && t[i + 1] === "{") { const a = i + 2; let deep = 1, j = a; for (; j < t.length && deep; j++) if (t[j] === "{") deep++; else if (t[j] === "}") deep--; if (i > from) r += dye(32, t.slice(from, i)); r += "${" + paintLine(t.slice(a, deep ? j : j - 1)); from = deep ? j : (r += "}", j); i = j - 1; TOKEN.lastIndex = 0; }
      }
      i = Math.min(i + 1, t.length); if (i > from) r += dye(32, t.slice(from, i)); TOKEN.lastIndex = i;
    } else { r += s; if (now && s === " ") fresh = true; }
  }
  return r;
};
let group = 0; N.shown = new Set();   // prototypes whose getters the console shows by value

/* ---------- formatter ---------- */
N.formatter = () => Fmt; let nextDepth = 2, usual = 2; const takeDepth = () => { const d = nextDepth; nextDepth = usual; return d; }; N.setDepth = d => { nextDepth = usual = d || Infinity; };   // console.dir(v, { depth })
const iterProto = G.Iterator?.prototype;
const nextOf = v => getProto(v).next, mapNext = nextOf(new Map().values()), setNext = nextOf(new Set().values());
const take = N.takeIterator = o => N.iteratorRest(o);   // only looks: Bun consumes the items when showing them, and that is a Bun bug (Eli's decision)
const isRest = kind => kind === "Map Iterator" || kind === "Set Iterator";
// The name the function or class has in the source; the "name" property only for native ones
const nameOf = f => {
  const text = apply(fnText, f, []), native = text.includes("[native code]"), d = native && getDesc(f, "name"); if (d && typeof d.value === "string") return d.value;
  const own = N.funcName(f); if (own !== undefined) return own;
  const k = classOf(f); if (k !== "Proxy") { const m = /^class\s+(?!extends\b)([^\s{<(\/]+)/.exec(text); if (m) return m[1]; }
  return "";   // no name in the source: the property does not count, as in Bun
};
// Symbol.toStringTag only as a value: a getter on a user class does not count, as in Bun
const tagOf = o => { for (let p = o; p; p = getProto(p)) { const d = getDesc(p, Symbol.toStringTag); if (d) { const t = d.get ? N.shown.has(p) || p === iterProto ? o[Symbol.toStringTag] : undefined : d.value; return typeof t === "string" && t ? t : undefined; } } };
const bytes = s => /[^\0-\x7f]/.test(s) ? s.replace(/[^\0-\x7f]/gu, c => c < "\u0800" ? "--" : c.length > 1 ? "----" : "---").length : s.length;   // the length in UTF-8, which is what Bun counts
// Object.prototype, from this context or another
const isRoot = p => p === objProto || getProto(p) === null && typeof getDesc(p, "__lookupGetter__")?.value === "function" && getDesc(p, "hasOwnProperty") !== undefined;
// The constructors of the language and the web print as classes; only Promise prints as a function, as in Bun
const isNativeClass = f => { const d = f !== Promise && getDesc(f, "prototype"); return !!d && !d.writable && getDesc(d.value ?? {}, "constructor")?.value === f && apply(fnText, f, []).includes("[native code]"); };
class Fmt {
  out = ""; est = 0; indent = group; depth = 0; seen = [];
  max = takeDepth(); constructor(single) { this.single = single; }
  add(s, n = s.length) { this.out += s; this.est += n; }
  ink(code, s, n = s.length) { this.out += this.colors ? `\x1b[0m\x1b[${code}m${s}\x1b[0m` : s; this.est += n; }   // the colors of Bun.inspect; the column count does not change
  mark(code, s, n = s.length) { this.out += this.colors ? `\x1b[${code}m${s}\x1b[0m` : s; this.est += n; }   // without the leading \x1b[0m
  comma() { this.out += this.colors ? "\x1b[0m\x1b[2m,\x1b[0m" : ","; }
  key(s) { this.add(this.colors ? `\x1b[0m${s}\x1b[2m:\x1b[0m ` : `${s}: `, s.length + 2); }
  line() { this.out += "\n" + apply(repeat, "  ", [this.indent]); this.est = this.indent * 2; }

  value(v, quote) {
    switch (typeof v) {
      case "string": if (quote) this.ink(32, quoteText(v), /[^\0-\xff]/.test(v) ? bytes(v) : v.length); else this.add(v, bytes(v)); return;
      case "number": this.ink(33, sameValue(v, -0) ? "-0" : String(v)); return;
      case "bigint": { const s = String(v); this.ink(33, s + "n", s.length); return; }
      case "symbol": this.ink(34, symText(v)); return;
      case "function": { const s = this.fn(v), c = /^\[class (.*?)(?: extends (.*))?\]$/s.exec(s); this.mark(36, s, c && c[1] !== "(anonymous)" ? c[1].length + (c[2] || "").length : 0); return; }   // the costs (2nd argument) were measured in Bun
      case "object": if (v === null) this.ink(33, "null"); else this.object(v); return;
      default: this.ink(v === undefined ? 2 : 33, String(v));
    }
  }
  fn(f) {
    if (f === hooks.buffers.Buffer) return "[class Buffer extends Uint8Array]";
    const kind = classOf(f);
    if (N.isMock?.(f)) return `[class ${getDesc(f, "name")?.value || "Mock"}]`; if (kind === "Proxy") { const t = proxyTarget(f); return t === null ? "<Revoked Proxy>" : typeof t === "function" ? this.fn(t) : "[Function]"; }
    const name = nameOf(f).replace(/^(?:bound )+/, "");
    if (apply(fnText, f, []).startsWith("class") || isNativeClass(f)) {
      const sup = getProto(f), s = typeof sup === "function" && nameOf(sup);
      return `[class ${name || "(anonymous)"}${s ? " extends " + s : ""}]`;
    }
    const k = { AsyncFunction: 1, GeneratorFunction: 1, AsyncGeneratorFunction: 1 }[kind] ? kind : "Function";
    return name ? `[${k}: ${name}]` : `[${k}]`;
  }
  ctorName(o) {
    for (let p = o; p && !isRoot(p); p = getProto(p)) {
      const d = getDesc(p, "constructor");
      if (d && typeof d.value === "function") return nameOf(d.value);
    }
    return "";
  }
  object(o) {
    let kind = classOf(o);
    while (kind === "Proxy") { o = proxyTarget(o); if (o === null) return this.add("<Revoked Proxy>"); if ( typeof o !== "object") return this.value(o, true); kind = classOf(o); }
    if (kind === "Date") { const t = Date.prototype.getTime.call(o); const s = t !== t ? "Invalid Date" : apply(dateIso, o, []); return this.ink(35, s, s.length + 2); }
    if (kind === "RegExp") return this.ink(31, apply(reText, o, []));
    if (N.isBlob?.(o)) {
      const [head, l, part] = N.blobText(o); this.add(this.colors ? head.replace(/^(\w+)( \()([^()]*)\)$/, "\x1b[0m$1\x1b[0m$2\x1b[33m$3\x1b[0m)") : head); if (!l.length) return; this.add(" {"); this.indent++; this.depth++;
      l.forEach(([k, v], i) => { if (i) this.out += ","; this.line(); this.add(`${k}: `); this.value(v, true); }); this.depth--; this.indent--; if (part) this.out += "\n"; this.line(); this.out += "}"; return;
    }
    const said = N.testLabel?.(o); if (said) { this.add(said[0]); if (said.length > 1) this.value(said[1], true); return; }   // the asymmetric matchers of bun:test
    if (N.webText?.(o, this)) return;
    if (N.params) { const p = N.params(o); if (p) return this.params(p); }
    if (this.seen.includes(o)) return this.ink(36, "[Circular]");
    if ((o === G || N.isVmGlobal?.(o)) && this.seen.length) return this.add("[Global Object]");
    const custom = o[CUSTOM]; if (typeof custom === "function" && !(hooks.buffers.isBuffer(o) && custom === hooks.buffers.Buffer.prototype.inspect)) return this.custom(o, custom);
    if (kind === "Error" && getProto(o) !== DOMException.prototype) { append(this.seen, o); this.wrong = (this.wrong ?? 0) + 1; this.error(o); this.wrong--; this.seen.pop(); return; }
    if (kind === "Promise") { this.add("Promise { ", 0); this.ink(36, `<${["pending", "resolved", "rejected"][promiseState(o)]}>`, 0); return this.add(" }", 0); }
    if (kind === "Number") return this.ink(33, `[Number: ${sameValue(Number(o), -0) ? "-0" : Number(o)}]`);
    if (kind === "Boolean") return this.ink(33, `[Boolean: ${Boolean.prototype.valueOf.call(o)}]`);
    if (kind === "String") return this.value(String.prototype.valueOf.call(o), this.depth > 0 || this.eager);
    if (kind === "WeakMap" || kind === "WeakSet") return this.add(kind + " {}", 0);
    const isMap = kind === "Map", isSet = kind === "Set", list = Array.isArray(o) || kind === "Arguments" || kind === "MappedArguments";
    if (this.depth > this.max && !(list && !o.length)) {
      const n = isMap || isSet ? kind : list ? "Array" : isRest(kind) ? kind.replace(" ", "") : "Object";
      if (!TYPED.test(kind) && kind !== "ArrayBuffer") return this.ink(36, `[${n} ...]`);
    }
    if (o instanceof Timeout || Immediate.is(o)) return this.add(o.label(), 0);
    const label = hooks.label?.(o); if (label) return this.add(label, 0);
    if (this.wrong && kind === "Uint8Array" && hooks.buffers.textOf) { const s = hooks.buffers.textOf(o); if (s !== undefined) return this.add(quoteText(s)); }   // inside an error, Bun shows bytes as text
    append(this.seen, o); this.depth++;
    if (list) this.array(o);
    else if (isMap || isSet) this.collection(o, isMap);
    else if (isRest(kind)) this.rest(kind, take(o));
    else if (hooks.buffers.isBuffer(o)) this.buffer(o);
    else if (TYPED.test(kind)) this.bytes(kind, o);
    else if (kind === "ArrayBuffer" || kind === "SharedArrayBuffer") this.bytes(kind, new Uint8Array(o));
    else if (kind === "DataView") this.bytes(kind, N.raw(o));
    else this.plain(o, kind);
    this.depth--; this.seen.pop();
  }
  custom(o, f) {
    const { inspect } = N.inspector(), depth = Math.max(0, (this.max < 8 ? this.max : this.bun ? 8 : 2) - this.depth), r = f.call(o, depth, { ...inspect.defaultOptions, depth: 2, ...this.colors ? { colors: true } : { stylize: s => `${s}` } }, inspect);
    if (typeof r === "string") this.add(r); else if (r === o) this.plain(o, classOf(o)); else this.value(r, true);
  }
  buffer(o) {
    this.add(hooks.buffers.show(o), 0);
    for (const k of ownKeys(o)) if (!(typeof k === "string" && String(k >>> 0) === k) && getDesc(o, k).enumerable) {
      const old = this.single; this.single = true; this.add(`, ${typeof k === "symbol" ? apply(describe, k, []) : k}: `, 0); this.prop(o, k); this.single = old;
    }
    this.add(">", 0);
  }
  bytes(name, a) {
    let s = `${name}(${a.length}) [`;
    if (a.length) {
      const n = Math.min(a.length, 513);
      for (let i = 0; i < n; i++) s += (i ? this.colors ? "\x1b[2m,\x1b[0m " : ", " : " ") + (this.colors ? dye(33, digits(a[i])) + (i < a.length - 1 ? "\x1b[0m" : "") : digits(a[i]));
      if (n < a.length) s += `, ... ${a.length - n} more`;
      s += " ";
    }
    this.add(s + "]", a.length ? 2 : 0);
  }
  array(a) {
    const len = a.length, extra = ownKeys(a).filter(k => (typeof k === "symbol" || k !== "length" && !(String(k >>> 0) === k)) && getDesc(a, k)?.enumerable);
    if (!len && !extra.length) return this.add("[]");
    this.indent++; this.est += 2;
    const first = 0 in a ? a[0] : undefined, big = (typeof first === "object" && first !== null && !/^(?:RegExp|String|Number|Boolean)$/.test(classOf(first))) || typeof first === "function";
    let broke = false, n = 0;
    if (!this.single && (big || len > 10 || this.est > MAX || this.sorted && len)) { broke = true; this.out += "["; this.line(); if (len > 10) this.est++; } else this.add("[ ");
    const sep = more => {
      this.comma(); this.est++;
      if (!this.single && (this.est > MAX || this.sorted && !more)) { broke = true; this.line(); } else this.add(" ");
    };
    for (let i = 0; i < len; i++) {
      if (n >= 100) { this.out += ","; this.line(); this.add(`... ${len - i} more items`); broke = true; break; }
      if (n) sep();
      if (!(i in a)) {
        let j = i; while (j < len && !(j in a)) j++;
        this.ink(2, j - i === 1 ? "empty item" : `${j - i} x empty items`); i = j - 1;
      } else { this.value(a[i], true); if (this.colors && typeof a[i] === "string") this.out += "\x1b[0m"; }
      n++;
    }
    for (const k of extra) { if (n++) sep(true); const s = typeof k === "symbol" ? `[${symText(k)}]` : k; this.add((s !== k || IDENT.test(k) ? s : quoteText(k)) + ": ", s.length + 1); this.prop(a, k); }
    this.indent--;
    if (broke) { this.line(); this.out += "]"; this.est = 1; } else { this.add(" ]", 2); if (this.est > MAX) this.est = 0; }
  }
  collection(o, isMap) {
    const n = o.size;
    if (!n) return this.add(isMap ? "Map {}" : "Set {}", 0);
    const start = this.est; this.add(`${isMap ? "Map" : "Set"}(${n}) {`); this.indent++; if (!this.single) this.est = start;   // here a line break does not reset the count
    let i = 0;
    const item = (v, k) => {
      if (this.single) { if (i++) { this.comma(); this.est++; } this.add(" "); } else { const e = this.est; this.line(); this.est = e; }
      if (isMap) { this.value(k, true); this.add(": ", 0); }
      this.value(v, true); if (!this.single) { this.comma(); this.est++; }
    };
    if (isMap) apply(mapForEach, o, [item]); else apply(setForEach, o, [item]);
    this.indent--; if (this.single) this.add(" }"); else this.close(this.est);
  }
  params(o) {
    const keys = Object.keys(o); if (!keys.length) return this.add("URLSearchParams {}", 0);
    this.add("URLSearchParams {"); this.indent++; this.depth++;
    for (const k of keys) { this.line(); this.add(`${quoteText(k)}: `); this.value(o[k], true); this.out += ","; }
    this.depth--; this.indent--; this.close(1);
  }
  close(est) { this.line(); this.out += "}"; this.est = est; }
  prop(o, k, self) {
    const d = getDesc(o, k); if (this.eager && o === self && (d.get || d.set)) return this.value(o[k], true);   // bun:test shows the value
    if (self !== undefined && d.get && temporals().has(o)) { let v; try { v = self[k]; } catch {} return this.value(v, true); }
    if (self !== undefined && d.get && (N.shown.has(o) || N.shown.has(getProto(o)) && !(o instanceof DOMException) || hooks.modules.isModuleObject(self) || isIntl(self))) return this.value(self[k], true);   // `module`: shows the values
    if (d.get || d.set) this.mark(36, d.get ? d.set ? "[Getter/Setter]" : "[Getter]" : "[Setter]"); else this.field(d.value);
  }
  field(v) { const twice = this.colors && typeof v === "string"; if (twice) this.out += "\x1b[0m\x1b[32m"; this.value(v, true); if (twice) this.out += "\x1b[0m"; }   // Bun paints a string that is a property value twice
  rest(kind, items) {   // what is left in a Map or Set iterator
    this.add(kind.replace(" ", "") + " { ", 0); if (!items.length) { this.out += apply(repeat, "  ", [this.indent]) + "}"; return; }
    this.indent++; for (const v of items) { this.line(); this.value(v, true); this.out += ","; } this.indent--; this.line(); this.out += "}";
  }
  plain(o, kind) {
    const proto = getProto(o), tag = tagOf(o);
    let name = proto === null ? tag === "Module" || tag === "ImportMeta" ? tag : "[Object: null prototype]" : this.ctorName(o); if (proto === null && tag && name[0] === "[") name = tag;
    if (proto !== null && tag && (N.shown.has(proto) || !name || name === "Object" || name === "Iterator")) name = tag;
    const bare = kind === "Generator" || kind === "AsyncGenerator" || kind === "String Iterator"; if (name === "Object" || bare) name = "";
    if (hooks.modules.isModuleObject(o)) name = "Module"; else if (isIntl(o)) name = tag.slice(5); else if (name.startsWith("Temporal.") && this.ctorName(o)) name = this.ctorName(o);
    const isNs = tag === "Module" && !Object.isExtensible(o), items = [], used = new Set(["constructor"]);
    for (let p = o, i = 0; p && !isRoot(p) && i < 5 && !bare && !(i && isNs); p = getProto(p), i++)
      for (const k of ownKeys(p)) {
        if (used.has(k) || k === "__proto__" && p !== o || k === "stack" && o instanceof DOMException) continue;
        let d; try { d = getDesc(p, k); } catch (e) { if (!isNs) throw e; }   // in a module cycle, what is not initialized yet is left out
        if (!d || (p === o || k === Symbol.toStringTag) && !d.enumerable) continue;
        used.add(k); append(items, [p, k]);
      }
    if (proto === DOMException.prototype) items.sort((a, b) => (a[1] === "code" ? 0 : 1) - (b[1] === "code" ? 0 : 1));   // in Bun's order
    let shown = items.filter(([p, k]) => k !== Symbol.toStringTag || p !== o || getDesc(p, k).get); if (!shown.length) shown = items; if (this.sorted) { const key = k => typeof k === "symbol" ? k.description ?? "" : k; shown = shown.filter(([p]) => p === o).toSorted(([, a], [, b]) => (a = key(a)) < (b = key(b)) ? -1 : a > b ? 1 : 0); }
    if (name) this.add(name + " ", 0);
    if (!shown.length) return this.add("{}", 0);
    this.add("{", 0); this.indent++;
    let i = 0;
    for (const [p, k] of shown) {
      i++; if (this.single) { if (i > 1) { this.comma(); this.est++; } this.add(" "); } else this.line();
      if (this.colors && typeof k === "symbol") this.add(`\x1b[0m\x1b[2m[${dye(34, symText(k))}\x1b[2m]:\x1b[0m `, symText(k).length + 4); else if (this.colors && !IDENT.test(k)) this.add(`${dye(32, quoteText(k))}\x1b[2m:\x1b[0m `, quoteText(k).length + 2); else this.key(typeof k === "symbol" ? `[${symText(k)}]` : IDENT.test(k) ? k : quoteText(k)); this.est -= typeof k === "symbol" ? 1 : IDENT.test(k) ? 2 : 3;
      this.prop(p, k, o); if (!this.single) this.comma();
    }
    this.indent--; if (this.single) this.add(" }"); else this.close(this.est + (i > 1 ? 3 : 2));
  }
  error(e) {
    const get = k => { try { return e[k]; } catch { return undefined; } };
    const name = String(get("name") ?? "Error"), msg = String(get("message") ?? ""), at = frames(get("stack")).map(place), own = ownKeys(e).filter(k => getDesc(e, k)?.enumerable);
    if (name === "ResolveMessage" || name === "BuildMessage") return this.add("error" + (msg ? ": " + msg : ""));
    const cause = get("cause"), chain = classOf(cause) === "Error" && !this.seen.includes(cause), left = chain && this.depth > 1, { depth } = this;
    const ink = this.colors, hot = ink && this.hot; if (at.length) this.out += snippet(at[0], ink);
    const code = get("code");
    const head = name === "Error" && msg ? typeof code === "string" && msg.startsWith(code + ": ") ? "" : "error" : name; if (ink) this.out += `\x1b[0m${hot ? "\x1b[31m" : ""}${head}${head && "\x1b[0m\x1b[2m:\x1b[0m "}${msg && `\x1b[1m${msg}\x1b[0m`}`; else this.add((head && head + ": ") + msg);
    const props = own.filter(k => !["name", "message", "stack", "line", "column"].includes(k) && !(k === "code" && typeof code === "string") && !(k === "cause" && chain));
    const hasCode = typeof code === "string", text = k => typeof k === "symbol" ? symText(k).slice(7, -1) : k;
    if (props.length || hasCode) {
      const colon = ink ? "\x1b[0m\x1b[2m:\x1b[0m " : ": ", wide = Math.max(...own.map(k => text(k).length), hasCode ? 4 : 0);
      for (const k of props) { this.out += `\n ${text(k).padStart(wide)}${colon}`; this.depth = this.max; this.prop(e, k); this.depth = depth; this.comma(); }
      if (hasCode) { this.out += `\n ${"code".padStart(wide)}${colon}`; if (ink) this.mark(32, quoteText(code)); else this.value(code, true); }
      this.out += "\n";
    }
    for (const f of at) this.out += `\n${ink ? paintFrame(f) : `      at ${f}`}`;
    if (at.length) this.out += "\n";
    const more = chain ? [cause] : []; if (!own.includes("errors") && Array.isArray(get("errors"))) for (const x of get("errors")) append(more, x);
    for (const c of more) { this.out += at.length ? "\n" : "\n\n"; if (left) this.out += "[Error ...]"; else { this.depth++; this.value(c, true); this.depth--; } }
  }
}
// the source lines Bun shows before the error: its own line and up to five above, cut at 1024 bytes
const texts = new Map(), NATIVE_ERRORS = /^(?:Error|(?:Type|Range|Syntax|Reference|Eval|URI|Aggregate)Error)\b/;
function linesOf(file) {
  if (!texts.has(file)) { if (texts.size > 7) texts.clear(); const t = N.sourceText(file); texts.set(file, t === undefined ? undefined : t.split("\n")); }
  return texts.get(file);
}
// `new X()`: on screen Bun points at the new; in error.stack, at X. The language's errors go without the new
function place(f) {
  const m = /^(.*):(\d+):(\d+)(\)?)$/.exec(f), t = m && linesOf(m[1].slice(m[1].lastIndexOf(" (") + 1).replace(/^\(/, ""))?.[m[2] - 1]; if (!t) return f;
  const col = m[3] - 1; let to = /\bnew\s+(?:[\w$]+\.)*$/.exec(t.slice(0, col))?.index;
  if (to === undefined) { const n = /^new\s+/.exec(t.slice(col)); if (!n || !NATIVE_ERRORS.test(t.slice(col + n[0].length))) return f; to = col + n[0].length; }
  else if (NATIVE_ERRORS.test(t.slice(col))) return f;
  return `${m[1]}:${m[2]}:${to + 1}${m[4]}`;
}
let root; function paintFrame(f) {
  const m = /^(?:(.*) \()?(.*?)(?::(\d+):(\d+))?\)?$/.exec(f), home = root ??= N.cwd(), at = m[2].startsWith(home) && /[\\/]/.test(m[2][home.length] ?? "") ? m[2].slice(0, home.length + 1) : "", fn = m[1] !== undefined;
  return `\x1b[0m      \x1b[2mat \x1b[0m${fn ? `\x1b[0m\x1b[${m[1] === "<anonymous>" ? "2m" : "1m\x1b[3m"}${m[1]}\x1b[0m\x1b[2m (\x1b[0m` : ""}\x1b[0m\x1b[36m\x1b[2m${at}\x1b[0m\x1b[36m${m[2].slice(at.length)}\x1b[0m${m[3] ? `\x1b[2m:\x1b[0m\x1b[33m${m[3]}\x1b[0m\x1b[2m:\x1b[33m${m[4]}\x1b[0m` : ""}${fn ? "\x1b[2m)\x1b[0m" : ""}`;
}
function snippet(frame, ink) {
  const m = /^(?:.*? \()?(.*?):(\d+):(\d+)\)?$/.exec(frame); if (!m) return "";
  const line = +m[2], col = +m[3], lastLines = linesOf(m[1]); if (!lastLines || line < 1 || line > lastLines.length) return "";
  const wide = String(line).length; let r = "", long;
  for (let n = Math.max(1, line - 5); n <= line; n++) { const t = lastLines[n - 1].trimEnd(), c = cut(t); long = c !== t; r += ink ? `\x1b[0m\x1b[1m${String(n).padStart(wide)} |\x1b[0m ${paintLine(c)}\n` : `${String(n).padStart(wide)} | ${c}\n`; }
  return r + (long ? "" : " ".repeat(wide + 2 + col) + (ink ? "\x1b[31m\x1b[1m^\x1b[0m" : "^")) + "\n";
}
function cut(t) {
  if (t.length <= 341) return t;
  let n = 0, i = 0; for (; i < t.length; i++) { const c = t.codePointAt(i), k = c < 128 ? 1 : c < 2048 ? 2 : c < 65536 ? 3 : 4; if (n + k > 1024) break; n += k; if (k === 4) i++; }
  return t.slice(0, i);
}
// their getters show with the value; read at the first need, since the engine makes Temporal at its first use
let temporalSet; const temporals = () => temporalSet ??= new Set(Object.values(Object.getOwnPropertyDescriptors(G.Temporal ?? {})).map(d => d.value?.prototype).filter(Boolean));
function isIntl(o) { const t = tagOf(o); return typeof t === "string" && t.startsWith("Intl.") && typeof G.Intl?.[t.slice(5)] === "function" && o instanceof G.Intl[t.slice(5)]; }
function frames(stack) {
  if (typeof stack !== "string") return [];
  const r = [];
  for (const l of stack.split("\n")) {
    const m = /^\s*at (?:(.*?) \()?(.*?)\)?$/.exec(l);
    if (!m || m[2] === "native" || m[2].startsWith("wirch:")) continue;
    const top = !m[1] || m[1] === "<eval>" || m[1] === "<module>";
    append(r, top ? m[2] : `${m[1]} (${m[2]})`);
  }
  return r;
}
const digits = v => typeof v === "bigint" ? v + "n" : sameValue(v, -0) ? "-0" : String(v);
function format(args, fd = 1, hot = false) {   // hot: console.error, in red
  const f = new Fmt(false), red = hot && painted(fd); f.colors = painted(fd); f.hot = red; f.out = apply(repeat, "  ", [group]); f.est = group * 2; const wrap = red && (args.length > 1 || typeof args[0] === "string"); if (wrap) f.out += "\x1b[0m\x1b[31m";
  let i = 0;
  while (i < args.length) {
    if (i) f.out += " ";
    let v = args[i++];
    if (typeof v !== "string" || i >= args.length || !v.includes("%")) { f.value(v, false); continue; }
    let p = 0;
    for (;;) {
      if (i >= args.length) { f.add(v.slice(p)); break; }   // with no more arguments, the rest prints as is: %% too
      const q = v.indexOf("%", p);
      if (q < 0 || q === v.length - 1) { f.add(v.slice(p)); break; }
      const c = v[q + 1];
      if (c === "%") { f.add(v.slice(p, q) + "%"); p = q + 2; continue; }
      if (!"sdifoOjc".includes(c) || i >= args.length) { f.add(v.slice(p, q + 2)); p = q + 2; continue; }
      f.add(v.slice(p, q)); p = q + 2;
      const a = args[i++];
      switch (c) {
        case "s":
          if (typeof a === "symbol") throw new TypeError("Cannot convert a symbol to a string");
          if (typeof a === "function" || a !== null && typeof a === "object" && getProto(a) !== null && !(a instanceof String || a instanceof Number || a instanceof Boolean)) f.add(String(a)); else f.value(a, typeof a === "object" && a !== null);
          break;
        case "d": case "i": case "f": {
          if (typeof a === "bigint") throw new TypeError("Conversion from 'BigInt' to 'number' is not allowed.");
          const n = typeof a === "symbol" ? NaN : Number(a); f.add(digits(c === "f" ? n : Math.trunc(n))); break;
        }
        case "j": f.add(stringify(a) ?? ""); break;
        case "c": break;
        default: f.value(a, false);
      }
    }
  }
  return f.out + (wrap ? "\x1b[0m\n" : "\n");
}

/* ---------- console ---------- */
const labelOf = l => { if (typeof l === "symbol") throw new TypeError("Cannot convert a symbol to a string"); return String(l); };
const counts = new Map(), times = new Map();
const pile = (e, above) => { Error.captureStackTrace(e, above); return frames(e.stack).map(f => (painted(1) ? paintFrame(f) : `      at ${f}`) + "\n").join(""); }, nothing = name => ({ [name]() {} })[name];
function trace(...a) { write(1, (a.length ? format(a) : "") + pile({}, trace)); }
function dir(v, o) {
  if (!arguments.length) return;
  const d = o?.depth; nextDepth = d === null ? Infinity : typeof d === "number" ? Math.max(0, Math.trunc(d) || 0) : 2;
  let s; const was = painted(1); if (o?.colors !== undefined) paints[1] = !!o.colors; try { s = format([v]); } finally { nextDepth = 2; paints[1] = was; } write(1, s);
}
const toOut = (...a) => { write(1, format(a)); }, toErr = (...a) => { write(2, format(a, 2, true)); }, warnOut = (...a) => { write(2, format(a, 2)); };
const plain = {}; N.nativePlain?.(plain); const width = N.textWidth = s => /^[ -~]*$/.test(s) ? s.length : plain.plainText(2, s, 0);
// Bun.inspect: the depth has no limit, and top-level strings are quoted too.
N.bunInspect = (v, o) => {
  const f = new Fmt(false); f.indent = 0; f.max = Infinity; f.bun = true; if (o !== null && typeof o === "object") {
    const { depth: d, colors, sorted, compact } = o, wrong = text => N.E.make(TypeError, "ERR_INVALID_ARG_TYPE", text); if (typeof d === "number") { if (d < 0) throw wrong(`expected depth to be greater than or equal to 0, got ${d}`); f.max = d === d ? Math.trunc(d) : 0; }
    f.colors = !!colors; f.sorted = !!sorted; f.single = !!compact;
  }
  f.value(v, true); return f.out;
};
function table(data, columns) { if (columns !== undefined && !Array.isArray(columns)) throw new TypeError('The "properties" argument must be an instance of Array.'); if (data === null || typeof data !== "object" && typeof data !== "function") return toOut(data); write(1, tableText(data, columns, painted(1))); }
const tableText = N.tableText = (data, columns, colors) => {
  columns = columns?.map(String);
  const isObj = v => v !== null && (typeof v === "object" || typeof v === "function");
  const kind = classOf(data), rows = [], cols = [], cell = v => { const f = new Fmt(true); f.indent = 0; f.colors = colors; f.value(v, false); return f.out; };
  let hasValue = false; if (columns) for (const k of columns) if (!cols.includes(k)) append(cols, k);
  const row = (index, v, key) => {
    const r = { index: String(index), key, cells: new Map() };
    if (isObj(v) && kind !== "Map") {
      for (const k of columns ?? Object.keys(v)) { if (!cols.includes(k)) append(cols, k); if (k in v) r.cells.set(k, cell(v[k])); }
    } else if (kind === "Map" || !columns) { hasValue = true; r.value = cell(v); }
    append(rows, r);
  };
  if (kind === "Map") { let i = 0; for (const [k, v] of data) row(i++, v, cell(k)); }
  else if (data[Symbol.iterator] != null) { let i = 0; for (const v of isRest(kind) ? take(data) : data) row(i++, v); }
  else for (const k of Object.keys(data)) row(k, data[k]);
  const head = [""], get = [r => r.index];
  if (kind === "Map") { append(head, "Key"); append(get, r => r.key); }
  for (const k of cols) { append(head, k); append(get, r => r.cells.get(k) ?? ""); }
  if (hasValue) { append(head, "Values"); append(get, r => r.value ?? ""); }
  const grid = rows.map(r => get.map(g => g(r))), w = head.map((h, i) => Math.max(width(h), ...grid.map(r => width(r[i])), 1) + 2);
  const bar = (a, b, c) => a + w.map(n => "─".repeat(n)).join(b) + c + "\n", text = r => "│" + r.map((s, i) => { const f = " ".repeat(w[i] - width(s) - 2); return i ? " " + s + f + " " : " " + f + s + " "; }).join("│") + "│\n";
  return bar("┌", "┬", "┐") + text(colors ? head.map(h => `\x1b[0m\x1b[1m${h || " "}\x1b[0m`) : head) + bar("├", "┼", "┤") + grid.map(text).join("") + bar("└", "┴", "┘");
};
const elapsed = t => { const d = now() - t; return d < 1000 ? d.toFixed(2) + "ms" : (d / 1000).toFixed(2) + "s"; };
const spent = l => { const t = elapsed(times.get(l)); return painted(2) ? `\x1b[0m\x1b[2m[\x1b[1m${t}\x1b[0m\x1b[2m]\x1b[0m` : `[${t}]`; };
const con = {
  debug: toOut, error: toErr, log: toOut, info: toOut, warn: warnOut,
  clear() { if (N.isTTY(1)) write(1, "\x1b[2J\x1b[3J\x1b[H"); },
  dir, dirxml(...a) { if (a.length) toOut(...a); }, table, trace,
  assert(ok, ...a) { if (!ok) toErr(...(a.length ? a : ["Assertion failed"])); },
  count(l = "default") { l = labelOf(l); const n = (counts.get(l) ?? 0) + 1; counts.set(l, n); write(1, painted(1) ? `\x1b[0m${l}\x1b[2m: \x1b[0m\x1b[33m${n}\x1b[0m\n` : `${l}: ${n}\n`); },
  countReset(l = "default") { counts.delete(labelOf(l)); },
  profile(l) { labelOf(l); }, profileEnd(l) { labelOf(l); },
  time(l = "default") { l = labelOf(l); if (!times.has(l)) times.set(l, now()); },
  timeEnd(l = "default") { l = labelOf(l); if (times.has(l)) { write(2, `${spent(l)} ${l}\n`); times.delete(l); } },
  timeLog(l = "default", ...a) { l = labelOf(l); if (times.has(l)) write(2, `${spent(l)} ${l}` + (a.length ? " " + format(a, 2).trimStart() : "\n")); },
  write: function (...a) { let n = 0; for (const v of a) { const b = typeof v === "string" ? v : ArrayBuffer.isView(v) ? N.raw(v) : v instanceof ArrayBuffer ? new Uint8Array(v) : `${v}`; n += typeof b === "string" ? bytes(b) : b.length; if (typeof b === "string") write(1, b); else { N.testHead?.(); if (b.length) N.writeBytes(1, b); } } return n; },
  async *[Symbol.asyncIterator]() { const d = new G.TextDecoder(); let s = "", any = false; for await (const c of G.Bun.stdin.stream()) { any = true; s += d.decode(c, { stream: true }); let i = 0, k; while ((k = s.indexOf("\n", i)) >= 0) { yield s.slice(i, k > i && s[k - 1] === "\r" ? k - 1 : k); i = k + 1; } if (i) s = s.slice(i); } s += d.decode(); if (any) yield s; },   // the input lines
  timeStamp: nothing("timeStamp"), takeHeapSnapshot: nothing("takeHeapSnapshot"),
  group(...a) { if (a.length) toOut(...a); group++; },
  groupEnd() { if (group) group--; },
};
con.groupCollapsed = con.group; con.record = nothing("record"); con.recordEnd = nothing("recordEnd"); con.screenshot = nothing("screenshot");

defProp(con, "Console", { value: N.embedded("console")(N, G, con), writable: true, enumerable: true, configurable: true });

/* ---------- context that follows the program (node:async_hooks) ---------- */
// The engine carries it through promises, await and jobs; keep carries it through the callbacks that come from the core. thrownIn: where the callback that failed was, for uncaughtException listeners.
const { context, setContext } = N;
const within = (kept, fn, self, args) => { const old = context(); setContext(kept); try { return apply(fn, self, args); } finally { setContext(old); } };
N.keep = fn => { const kept = context(); return kept === undefined ? fn : function (...args) { try { return within(kept, fn, this, args); } catch (e) { N.thrownIn = kept; throw e; } }; };
N.whereThrown = fn => { const kept = N.thrownIn; N.thrownIn = undefined; return kept === undefined ? fn() : within(kept, fn, undefined, []); };

/* ---------- timers ---------- */
const short = s => { if (s.length > 28) s = s.slice(0, 25) + "..."; return s.includes("'") ? stringify(s) : `'${s}'`; };
const marks = { "\b": "\\b", "\t": "\\t", "\n": "\\n", "\f": "\\f", "\r": "\\r", "\\": "\\\\" };
const quoted = s => { const q = s.includes("'") ? '"' : "'"; return q + s.replace(/[\0-\x1f\x7f-\x9f\\"]/g, c => c === '"' ? q === c ? '\\"' : c : marks[c] ?? "\\x" + c.charCodeAt(0).toString(16).padStart(2, "0")) + q; };
const received = v => {
  if (v == null) return String(v);
  if (typeof v === "function") return "function " + v.name;
  if (typeof v === "object") { if (typeof v.constructor === "function" && v.constructor.name) return "an instance of " + v.constructor.name; const f = new Fmt(true); f.value(v, true); return f.out; }
  return `type ${typeof v} (${typeof v === "string" ? short(v) : typeof v === "bigint" ? v + "n" : typeof v === "symbol" ? symText(v) : sameValue(v, -0) ? "-0" : v})`;
};
const errorProtos = new Map();
const E = {
  typed: (name, expected, v) => E.make(TypeError, "ERR_INVALID_ARG_TYPE", `The "${name}" ${name.includes(".") ? "property" : "argument"} must be ${expected}. Received ${received(v)}`),
  make(Type, code, message) {
    let p = errorProtos.get(code + Type.name);
    if (!p) errorProtos.set(code + Type.name, p = Object.assign(Object.create(Type.prototype), { name: Type.name, code, toString() { return `${this.name} [${this.code}]: ${this.message}`; } }));
    return Object.setPrototypeOf(new Type(message), p);
  },
  arg: (name, expected, v) => E.make(TypeError, "ERR_INVALID_ARG_TYPE", `The "${name}" argument must be ${expected}. Received ${received(v)}`),
  value(name, v, reason = "is invalid") { const f = new Fmt(true); if (typeof v === "string") f.out = quoted(v); else f.value(v, true); return E.make(TypeError, "ERR_INVALID_ARG_VALUE", `The argument '${name}' ${reason}. Received ${f.out}`); },
  property(name, v, reason = "is invalid") { const e = E.value(name, v, reason); e.message = e.message.replace("argument", "property"); return e; },
  range(name, text, v) {
    const big = typeof v === "bigint"; let s = sameValue(v, -0) ? "-0" : String(v);
    if (big ? v > 4294967296n || v < -4294967296n : Number.isInteger(v) && Math.abs(v) > 4294967296) for (let i = s.length - 3, low = s[0] === "-" ? 1 : 0; i > low; i -= 3) s = s.slice(0, i) + "_" + s.slice(i);
    return E.make(RangeError, "ERR_OUT_OF_RANGE", `The value of "${name}" is out of range. It must be ${text}. Received ${s}${big ? "n" : ""}`);
  },
  integer(v, name) { if (typeof v !== "number") throw E.arg(name, "of type number", v); if (!Number.isInteger(v)) throw E.range(name, "an integer", v); return v; },
};
N.received = received; N.E = E;
let inspecting; N.inspector = () => inspecting ??= N.embedded("inspect")(N, G);
N.errorStack = (e, stack) => e instanceof DOMException ? apply(errText, e, []) : stack;

const live = new Map();
const bad = m => E.make(TypeError, "ERR_INVALID_ARG_TYPE", m);
let ids = 0;   // a single counter, as in Bun
// With the fake clock of bun:test on, a timer is one of its objects; otherwise, the number of a libuv timer.
const stopTimer = t => { if (typeof t === "object") t.stop(); else N.timerStop(t); }, refTimer = (t, on) => { if (typeof t !== "object") N.timerRef(t, on); };
class Timeout {
  #fn; #ms; #repeat; #id = ++ids; #native; #ref = true; #dead = false; #cleared = false; #fake;   // dead: it ran or was cancelled; a cancelled one does not come back even with refresh
  constructor(fn, ms, repeat, fake) { this.#fake = fake; this.#fn = N.keep(fn); this.#ms = ms; this.#repeat = repeat; this.#start(); }
  #start() {
    this.#dead = false;
    const run = () => { if (!this.#repeat) live.delete(this.#id); try { this.#fn(); } finally { if (!this.#repeat && this.#native === n) this.#dead = true; } }, n = this.#native = this.#fake?.(run, this.#ms, this.#repeat) ?? N.timerStart(run, this.#ms, this.#repeat);
    if (!this.#ref) refTimer(n, false);
    live.set(this.#id, this);
  }
  static { this.prototype.label = function () { return `Timeout (#${this.#id}${this.#repeat ? ", repeats" : ""})`; }; Object.defineProperty(this.prototype, "label", { enumerable: false }); }
  close() { stopTimer(this.#native); live.delete(this.#id); this.#dead = this.#cleared = true; return this; }
  static { defProp(this.prototype, Symbol.dispose, { value: function () { this.close(); }, writable: true, configurable: true }); defProp(this.prototype[Symbol.dispose], "name", { value: "" }); defProp(this.prototype, Symbol.toStringTag, { value: "Timeout", configurable: true }); }
  refresh() { if (this.#cleared) return this; stopTimer(this.#native); live.delete(this.#id); this.#start(); return this; }
  get _destroyed() { return this.#dead; }
  ref() { this.#ref = true; refTimer(this.#native, true); return this; }
  unref() { this.#ref = false; refTimer(this.#native, false); return this; }
  hasRef() { return this.#ref && !this.#dead; }
  [Symbol.toPrimitive]() { return this.#id; }
}
const warned = new Set(), warnTime = ms => {   // like Node: NaN and negative warn once; too large, always
  const [name, why] = ms !== ms ? ["NaN", "is not a number"] : ms < 0 ? ["Negative", "is a negative number"] : ["Overflow", "does not fit into a 32-bit signed integer"]; if (warned.has(name)) return; if (name !== "Overflow") warned.add(name);
  G.process.emitWarning(`${ms} ${why}.\nTimeout duration was set to 1.`, `Timeout${name}Warning`);
};
const timer = (name, repeat, fake) => function (fn, ms, ...args) {
  if (!arguments.length) throw bad(name + " requires 1 argument (a function)");
  if (typeof fn !== "function") throw bad(name + " expects a function");
  const given = ms; ms = Math.trunc(Number(ms)); if (given !== undefined && !(ms >= 0 && ms <= 2147483647) && G.process) warnTime(Number(given)); if (!(ms >= 1 && ms <= 2147483647)) ms = ms === 0 && arguments.length > 1 && !repeat && fake ? 0 : 1;
  const t = new Timeout(() => apply(fn, t, args), ms, repeat, fake); return t;
};
const clearTimer = t => {
  if (t instanceof Timeout) t.close();
  else if (typeof t === "number" || typeof t === "string") live.get(Number(t))?.close();
};
class Immediate {
  #run; #ref = true; #done = false; #stop; #id = ++ids;
  constructor(run) { this.#run = N.keep(run); }
  static { this.prototype.label = function () { return `Immediate (#${this.#id})`; }; Object.defineProperty(this.prototype, "label", { enumerable: false }); }
  static { defProp(this.prototype, Symbol.dispose, { value: function () { Immediate.clear(this); }, writable: true, configurable: true }); defProp(this.prototype[Symbol.dispose], "name", { value: "" }); defProp(this.prototype, Symbol.toStringTag, { value: "Immediate", configurable: true }); }
  static start(i, stop) { i.#stop = stop; return i; }
  static run(i) { const f = i.#run; i.#run = null; if (f) try { f(); } finally { i.#done = true; } }
  static clear(i) { if (Immediate.is(i) && i.#run) { i.#run = null; i.#done = true; i.#stop?.(); } }
  static keeps(i) { return i.hasRef(); }
  static is(i) { return typeof i === "object" && i !== null && #run in i; }
  get _destroyed() { return this.#done; }
  hasRef() { return this.#ref && !!this.#run; }
  ref() { this.#ref = true; this.#stop?.(true); return this; }
  unref() { this.#ref = false; this.#stop?.(false); return this; }
  [Symbol.toPrimitive]() { return this.#id; }
}
const immediate = start => function (fn, ...args) {
  if (!arguments.length) throw bad("setImmediate requires 1 argument (a function)");
  if (typeof fn !== "function") throw bad("setImmediate expects a function");
  const i = new Immediate(() => apply(fn, i, args)); return Immediate.start(i, start(i));
};
const clearImmediate = t => { if (Immediate.is(t)) Immediate.clear(t); else if (typeof t !== "object") clearTimer(t); };
N.timerKit = { timer, immediate, Immediate };
const def = (name, fn, length) => { Object.defineProperty(fn, "name", { value: name }); if (length !== undefined) Object.defineProperty(fn, "length", { value: length }); Object.defineProperty(G, name, { value: fn, writable: true, configurable: true, enumerable: true }); };

if (alone) {
  defProp(G, "console", { value: con, writable: true, configurable: true, enumerable: true });
  def("setTimeout", timer("setTimeout", false), 1); def("setInterval", timer("setInterval", true), 1); def("clearTimeout", t => clearTimer(t), 1); def("clearInterval", t => clearTimer(t), 1); def("clearImmediate", clearImmediate, 1);
  def("setImmediate", immediate(i => { const id = N.timerStart(() => Immediate.run(i), 1, false, true); return ref => ref === undefined ? N.timerStop(id) : N.timerRef(id, ref); }), 1);
}
return { now, classOf, proxyTarget, promiseState, getProto, getDesc, ownKeys, stringify, errText, defProp, append, apply, sameValue, symText, write, DOMException, Fmt, format, con, timer, clearTimer, Immediate, immediate, clearImmediate, def, resetGroup() { group = 0; } };
})
