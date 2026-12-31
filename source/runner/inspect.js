// util.inspect, util.format and util.formatWithOptions, in the Node format that Bun 1.5.0 uses (the console has another format: see console.c).
(function (N, G) {
"use strict";
const { E, classOf } = N, { apply, ownKeys } = Reflect, { getPrototypeOf, getOwnPropertyDescriptor: descriptor, getOwnPropertyNames, getOwnPropertySymbols, keys: keysOf, hasOwn } = Object;
const getter = (P, k) => { const f = descriptor(P, k).get; return o => apply(f, o, []); }, method = f => (o, ...a) => apply(f, o, a);
const typedName = getter(getPrototypeOf(Uint8Array.prototype), Symbol.toStringTag), mapSize = getter(Map.prototype, "size"), setSize = getter(Set.prototype, "size");
const mapEach = method(Map.prototype.forEach), setEach = method(Set.prototype.forEach), fnText = method(Function.prototype.toString), errorText = method(Error.prototype.toString);
const regText = method(RegExp.prototype.toString), dateText = method(Date.prototype.toISOString), dateTime = method(Date.prototype.getTime), symText = method(Symbol.prototype.toString), inherits = method(Function.prototype[Symbol.hasInstance]);
const custom = Symbol.for("nodejs.util.inspect.custom"), OBJECT = 0, ITEM = 1, EXTRAS = 2;
const defaults = Object.seal({ showHidden: false, depth: 2, colors: false, customInspect: true, showProxy: false, maxArrayLength: 100, maxStringLength: 10000, breakLength: 80, compact: 3, sorted: false, getters: false, numericSeparator: false });
const builtin = new Set(getOwnPropertyNames(G).filter(k => /^[A-Z][a-zA-Z0-9]+$/.test(k) && !["SharedArrayBuffer", "URL", "URLSearchParams", "Buffer"].includes(k)));
const strip = s => s.replace(/[\u001B\u009B][[\]()#;?]*(?:(?:(?:(?:;[-a-zA-Z\d\/#&.:=?%@~_]+)*|[a-zA-Z\d]+(?:;[-a-zA-Z\d\/#&.:=?%@~_]*)*)?(?:\u0007|\u001B\u005C|\u009C))|(?:(?:\d{1,4}(?:;\d{0,4})*)?[\dA-PR-TZcf-nq-uy=><~]))/g, "");

function inspect(value, options) {
  const ctx = { budget: 0, level: 0, seen: [], current: 0, circular: undefined, stylize: plain, ...defaults };
  if (arguments.length > 1) {
    if (arguments.length > 2) { if (arguments[2] !== undefined) ctx.depth = arguments[2]; if (arguments.length > 3 && arguments[3] !== undefined) ctx.colors = arguments[3]; }
    if (typeof options === "boolean") ctx.showHidden = options;
    else if (options) for (const k of keysOf(options)) if (hasOwn(defaults, k) || k === "stylize") ctx[k] = options[k]; else ctx.user ??= options;
  }
  if (ctx.colors) ctx.stylize = color;
  if (ctx.maxArrayLength === null) ctx.maxArrayLength = Infinity;
  if (ctx.maxStringLength === null) ctx.maxStringLength = Infinity;
  return format(ctx, value, 0);
}
inspect.custom = custom;
Object.defineProperty(inspect, "defaultOptions", { get: () => defaults, set(v) { if (v === null || typeof v !== "object") throw E.arg("options", "of type object", v); Object.assign(defaults, v); } });
Object.defineProperty(inspect, "replDefaults", { get: () => ({ ...defaults, showProxy: true }), set(v) {} });
const alias = { grey: "gray", blackBright: "gray", swapcolors: "inverse", swapColors: "inverse", crossedout: "strikethrough", crossedOut: "strikethrough", strikeThrough: "strikethrough", conceal: "hidden", faint: "dim", doubleUnderline: "doubleunderline", bgGrey: "bgGray", bgBlackBright: "bgGray" };
const colors = inspect.colors = { __proto__: null, reset: [0, 0], bold: [1, 22], dim: [2, 22], italic: [3, 23], underline: [4, 24], blink: [5, 25], inverse: [7, 27], hidden: [8, 28], strikethrough: [9, 29], doubleunderline: [21, 24], black: [30, 39], red: [31, 39], green: [32, 39], yellow: [33, 39], blue: [34, 39], magenta: [35, 39], cyan: [36, 39], white: [37, 39], bgBlack: [40, 49], bgRed: [41, 49], bgGreen: [42, 49], bgYellow: [43, 49], bgBlue: [44, 49], bgMagenta: [45, 49], bgCyan: [46, 49], bgWhite: [47, 49], framed: [51, 54], overlined: [53, 55], gray: [90, 39], redBright: [91, 39], greenBright: [92, 39], yellowBright: [93, 39], blueBright: [94, 39], magentaBright: [95, 39], cyanBright: [96, 39], whiteBright: [97, 39], bgGray: [100, 49], bgRedBright: [101, 49], bgGreenBright: [102, 49], bgYellowBright: [103, 49], bgBlueBright: [104, 49], bgMagentaBright: [105, 49], bgCyanBright: [106, 49], bgWhiteBright: [107, 49] };
for (const k in alias) Object.defineProperty(colors, k, { get() { return this[alias[k]]; }, set(v) { this[alias[k]] = v; }, configurable: true, enumerable: false });
function highlightRegExp(text) {   // delimiters in green, text in yellow, options in red
  const end = text.lastIndexOf("/"), paint = (s, c) => s && `\x1B[${colors[c][0]}m${s}\x1B[${colors[c][1]}m`;
  return paint("/", "green") + paint(text.slice(1, end), "yellow") + paint("/", "green") + paint(text.slice(end + 1), "red");
}
inspect.styles = { __proto__: null, special: "cyan", number: "yellow", bigint: "yellow", boolean: "yellow", undefined: "grey", null: "bold", string: "green", symbol: "green", date: "magenta", regexp: highlightRegExp, module: "underline" };
const plain = s => s;
function color(s, style) { const c = inspect.styles[style]; if (typeof c === "function") return c(s); const p = c === undefined ? undefined : colors[c]; return p ? `\x1B[${p[0]}m${s}\x1B[${p[1]}m` : s; }
const userOptions = ctx => { const r = { stylize: (s, k) => { s = `${s}`; return s === "" ? "" : ctx.stylize(s, k); } }; for (const k in defaults) r[k] = ctx[k]; return Object.assign(r, ctx.user); };

/* ---------- strings ---------- */
const meta = ["\\x00", "\\x01", "\\x02", "\\x03", "\\x04", "\\x05", "\\x06", "\\x07", "\\b", "\\t", "\\n", "\\x0B", "\\f", "\\r"];
function escape(s) {
  let q = "'"; if (s.includes("'")) { if (!s.includes('"')) q = '"'; else if (!s.includes("`") && !s.includes("${")) q = "`"; }
  return q + s.replace(q === "'" ? /[\0-\x1f'\\\x7f-\x9f\ud800-\udfff]/gu : /[\0-\x1f\\\x7f-\x9f\ud800-\udfff]/gu, c => { const n = c.charCodeAt(0); return c === "'" ? "\\'" : c === "\\" ? "\\\\" : n >= 0xD800 ? "\\u" + n.toString(16) : meta[n] ?? "\\x" + n.toString(16).toUpperCase(); }) + q;
}
const group3 = s => { const neg = s[0] === "-" ? 1 : 0; let r = "", i = s.length; for (; i >= neg + 4; i -= 3) r = `_${s.slice(i - 3, i)}${r}`; return i === s.length ? s : s.slice(0, i) + r; };
function number(fn, n, separator) {
  if (!separator) return fn(Object.is(n, -0) ? "-0" : `${n}`, "number");
  const i = Math.trunc(n), s = String(i);
  if (i === n) return fn(!isFinite(n) || s.includes("e") ? s : group3(s), "number");
  if (Number.isNaN(n)) return fn(s, "number");
  let r = "", f = String(n).slice(s.length + 1); for (; f.length > 3; f = f.slice(3)) r += f.slice(0, 3) + "_";
  return fn(`${group3(s)}.${r}${f}`, "number");
}
const bigint = (fn, n, separator) => fn(separator ? group3(`${n}`) + "n" : `${n}n`, "bigint");
const more = (n, what = "item") => `... ${n} more ${what}${n > 1 ? "s" : ""}`;
function primitive(fn, v, ctx) {
  switch (typeof v) {
    case "string": {
      let tail = ""; const { maxStringLength: max } = ctx;
      if (v.length > max) { tail = more(v.length - max, "character"); v = v.slice(0, max); }
      if (ctx.compact !== true && v.length > 16 && v.length > ctx.breakLength - ctx.level - 4) return v.split(/(?<=\n)/).map(l => fn(escape(l), "string")).join(` +\n${" ".repeat(ctx.level + 2)}`) + tail;
      return fn(escape(v), "string") + tail;
    }
    case "number": return number(fn, v, ctx.numericSeparator);
    case "bigint": return bigint(fn, v, ctx.numericSeparator);
    case "boolean": return fn(`${v}`, "boolean");
    case "undefined": return fn("undefined", "undefined");
    default: return fn(symText(v), "symbol");
  }
}

/* ---------- names ---------- */
const isInstance = (o, f) => { try { return o instanceof f; } catch { return false; } };
const isModule = o => getPrototypeOf(o) === null && isNamespace(o), isNamespace = o => { if (Object.isExtensible(o)) return false; const d = descriptor(o, Symbol.toStringTag); return !!d && d.value === "Module" && !d.writable && !d.configurable; };
N.isModule = isModule;
function ctorName(o, ctx, depth, protoProps) {
  if (typeof o === "object" && isModule(o)) return depth > ctx.depth && ctx.depth !== null ? "Module <Complex prototype>" : `Module <[Object: null prototype]${ctx.showHidden ? "" : " {}"}>`;
  let first; const start = o;
  while (o || typeof o === "function") {
    const d = descriptor(o, "constructor");
    if (d !== undefined && typeof d.value === "function" && d.value.name !== "" && isInstance(start, d.value)) {
      if (protoProps !== undefined && (first !== o || !builtin.has(d.value.name))) inherited(ctx, start, first || start, depth, protoProps);
      return String(d.value.name);
    }
    o = getPrototypeOf(o); if (first === undefined) first = o;
  }
  if (first === null) return null;
  const res = kindName(start); if (depth > ctx.depth && ctx.depth !== null) return `${res} <Complex prototype>`;
  const up = ctorName(first, ctx, depth + 1, protoProps);
  return up === null ? `${res} <${inspect(first, { ...userOptions(ctx), customInspect: false, depth: -1 })}>` : `${res} <${up}>`;
}
const kindName = o => { const k = classOf(o); return k === "MappedArguments" ? "Arguments" : typeof o === "object" && isNamespace(o) ? "Module" : k; };
function inherited(ctx, main, o, depth, out) {
  let n = 0, keys, seen;
  do {
    if (n !== 0 || main === o) { o = getPrototypeOf(o); if (o === null) break; const d = descriptor(o, "constructor"); if (d !== undefined && typeof d.value === "function" && builtin.has(d.value.name)) break; }
    if (n === 0) seen = new Set(); else for (const k of keys) seen.add(k);
    keys = ownKeys(o); ctx.seen.push(main);
    for (const k of keys) {
      if (k === "constructor" || hasOwn(main, k) || n !== 0 && seen.has(k)) continue;
      const d = descriptor(o, k); if (typeof d.value === "function") continue;
      const s = property(ctx, o, depth, k, OBJECT, d, main); out.push(ctx.colors ? `\x1B[2m${s}\x1B[22m` : s);
    }
    ctx.seen.pop();
  } while (++n !== 3);
}
function prefix(name, tag, fallback, size = "") {
  if (name === null) return tag !== "" && fallback !== tag ? `[${fallback}${size}: null prototype] [${tag}] ` : `[${fallback}${size}: null prototype] `;
  return tag !== "" && name !== tag ? `${name}${size} [${tag}] ` : `${name}${size} `;
}
function keysFor(o, hidden) {
  const symbols = getOwnPropertySymbols(o); let keys;
  if (hidden) { keys = getOwnPropertyNames(o); keys.push(...symbols); return keys; }
  try { keys = keysOf(o); } catch { keys = getOwnPropertyNames(o); }
  for (const s of symbols) if (descriptor(o, s)?.enumerable) keys.push(s); return keys;
}
const isIndex = k => typeof k === "string" && /^(?:0|[1-9]\d*)$/.test(k) && k < 4294967295;
const extraKeys = (o, hidden) => keysFor(o, hidden).filter(k => !isIndex(k));
function functionBase(f, name, tag) {
  const text = fnText(f), own = hasOwn(f, "name") && f.name;
  if (text.startsWith("class") && text.endsWith("}")) {
    let s = `class ${own || "(anonymous)"}`;
    if (name !== "Function" && name !== null) s += ` [${name}]`;
    if (tag !== "" && name !== tag) s += ` [${tag}]`;
    if (name !== null) { const up = getPrototypeOf(f)?.name; if (up) s += ` extends ${up}`; } else s += " extends [null prototype]";
    return `[${s}]`;
  }
  const k = classOf(f), type = k === "AsyncFunction" || k === "GeneratorFunction" || k === "AsyncGeneratorFunction" ? k : "Function";
  let s = `[${type}`; if (name === null) s += " (null prototype)"; s += f.name === "" ? " (anonymous)" : `: ${typeof f.name === "string" ? f.name : inspect(f.name)}`; s += "]";
  if (name !== type && name !== null) s += ` ${name}`; if (tag !== "" && name !== tag) s += ` [${tag}]`; return s;
}

/* ---------- values ---------- */
function format(ctx, value, depth, typed) {
  if (value === null) return ctx.stylize("null", "null");
  if (typeof value !== "object" && typeof value !== "function") return primitive(ctx.stylize, value, ctx);
  const context = value; let proxied = false;
  while (classOf(value) === "Proxy") {
    if (ctx.showProxy) return proxy(ctx, value, depth);
    value = N.proxyTarget(value); proxied = true; if (value === null || typeof value !== "object" && typeof value !== "function") return ctx.stylize("<Revoked Proxy>", "special");
  }
  if (ctx.customInspect) {
    const f = value[custom];
    if (typeof f === "function" && f !== inspect && !(descriptor(value, "constructor")?.value?.prototype === value)) {
      const r = f.call(context, ctx.depth === null ? null : ctx.depth - depth, userOptions(ctx), inspect);
      if (r !== context) return (r === null || typeof r !== "object" ? `${String(r)}` : format(ctx, r, depth)).replaceAll("\n", `\n${" ".repeat(ctx.level)}`);
    }
  }
  if (ctx.seen.includes(value) || ctx.circular?.has(value)) {
    ctx.circular ??= new Map(); let i = ctx.circular.get(value); if (i === undefined) ctx.circular.set(value, i = ctx.circular.size + 1);
    return ctx.stylize(`[Circular *${i}]`, "special");
  }
  return raw(ctx, value, depth, typed);
}
function proxy(ctx, v, depth) {
  if (depth > ctx.depth && ctx.depth !== null) return ctx.stylize("Proxy [Array]", "special");
  depth++; ctx.level += 2; const r = [format(ctx, N.proxyTarget(v), depth), format(ctx, N.proxyTarget(v, true), depth)]; ctx.level -= 2;
  return reduce(ctx, r, "", ["Proxy [", "]"], EXTRAS, depth);
}
const boxes = { Number: ["Number", Number.prototype.valueOf], String: ["String", String.prototype.valueOf], Boolean: ["Boolean", Boolean.prototype.valueOf], BigInt: ["BigInt", BigInt.prototype.valueOf], Symbol: ["Symbol", Symbol.prototype.valueOf] };
function raw(ctx, v, depth, typed) {
  const kind = classOf(v), hidden = ctx.showHidden, protoProps = hidden && (depth <= ctx.depth || ctx.depth === null) ? [] : undefined;
  const name = ctorName(v, ctx, depth, protoProps); if (protoProps !== undefined && !protoProps.length) return raw2(ctx, v, depth, typed, kind, name, undefined);
  return raw2(ctx, v, depth, typed, kind, name, protoProps);
}
function raw2(ctx, v, depth, typed, kind, name, protoProps) {
  if (kind === "Object" && isModule(v)) kind = "Module";
  const hidden = ctx.showHidden; let tag; try { tag = v[Symbol.toStringTag]; } catch { tag = ""; }
  if (typeof tag !== "string" || tag !== "" && (hidden ? hasOwn(v, Symbol.toStringTag) : descriptor(v, Symbol.toStringTag)?.enumerable)) tag = "";
  let base = "", items = () => [], braces, keys, type = OBJECT, size; const bare = () => !keys.length && protoProps === undefined;
  const typedKind = typeof v === "object" ? typedName(v) : undefined;
  if (Array.isArray(v)) {
    const p = name !== "Array" || tag !== "" ? prefix(name, tag, "Array", `(${v.length})`) : "";
    keys = extraKeys(v, hidden); braces = [`${p}[`, "]"]; if (!v.length && bare()) return `${braces[0]}]`; type = EXTRAS; items = arrayItems;
  } else if (kind === "Set" || kind === "Map") {
    size = kind === "Set" ? setSize(v) : mapSize(v); const p = prefix(name, tag, kind, `(${size})`); keys = keysFor(v, hidden);
    if (!size && bare()) return `${p}{}`; braces = [`${p}{`, "}"]; items = kind === "Set" ? setItems : mapItems;
  } else if (typedKind !== undefined) {
    keys = extraKeys(v, hidden); size = v.length; const p = prefix(name, tag, name === null ? typedKind : "", `(${size})`); braces = [`${p}[`, "]"];
    if (!size && !hidden) return `${braces[0]}]`; type = EXTRAS; items = typedItems;
  } else {
    keys = keysFor(v, hidden); braces = ["{", "}"];
    if (kind === "Arguments" || kind === "MappedArguments") braces[0] = `${name === null ? "[Arguments: null prototype] " : "[Arguments] "}{`;
    else if (typeof v === "function") { base = functionBase(v, name, tag); if (bare()) return ctx.stylize(base, "special"); }
    else if (kind === "RegExp") { base = regText(name !== null ? v : new RegExp(v)); const p = prefix(name, tag, "RegExp"); if (p !== "RegExp ") base = p + base; if (bare() || depth > ctx.depth && ctx.depth !== null) return ctx.stylize(base, "regexp"); }
    else if (kind === "Date") { const t = dateTime(v); base = t !== t ? "Invalid Date" : dateText(v); const p = prefix(name, tag, "Date"); if (p !== "Date ") base = p + base; if (bare()) return ctx.stylize(base, "date"); }
    else if ((kind === "Error" || v instanceof Error) && v !== Error.prototype || kind === "DOMException") { base = error(v, name, tag, ctx, keys); if (bare()) return base; }
    else if (kind === "ArrayBuffer" || kind === "SharedArrayBuffer") {
      const p = prefix(name, tag, kind); if (typed === undefined) items = bufferItems; else if (bare()) return `${p}{ [byteLength]: ${number(ctx.stylize, v.byteLength, false)} }`;
      braces[0] = `${p}{`; keys.unshift("byteLength");
    } else if (kind === "DataView") { braces[0] = `${prefix(name, tag, "DataView")}{`; keys.unshift("byteLength", "byteOffset", "buffer"); }
    else if (kind === "Promise") { braces[0] = `${prefix(name, tag, "Promise")}{`; items = promiseItems; }
    else if (kind === "WeakSet" || kind === "WeakMap") { braces[0] = `${prefix(name, tag, kind)}{`; items = hidden ? () => [""] : () => [ctx.stylize("<items unknown>", "special")]; }
    else if (kind === "Module") { braces[0] = `${prefix(name, tag, "Module")}{`; items = moduleItems; }
    else if (boxes[kind]) {
      const inner = apply(boxes[kind][1], v, []); if (kind === "String") keys = keys.filter(k => !isIndex(k));
      base = `[${boxes[kind][0]}`; if (name !== kind) base += name === null ? " (null prototype)" : ` (${name})`;
      base += `: ${primitive(plain, inner, { ...ctx, breakLength: Infinity })}]`; if (tag !== "" && tag !== name) base += ` [${tag}]`;
      if (bare()) return ctx.stylize(base, kind.toLowerCase());
    } else if (kind === "Map Iterator" || kind === "Set Iterator") {
      const pairs = N.iteratorRest(v, true); braces[0] = `[${tag === kind ? "" : tag === "" ? "" : tag + "] ["}${pairs ? kind.replace("Iterator", "Entries") : kind}] {`; items = pairs ? pairItems : restItems;
    } else if (name === "Object" && tag === "") { if (bare()) return "{}"; }
    else { const p = prefix(name, tag, "Object"); if (bare()) return `${p}{}`; braces[0] = `${p}{`; }
  }
  if (depth > ctx.depth && ctx.depth !== null) return ctx.stylize(`[${name === null ? prefix(name, tag, Array.isArray(v) ? "Array" : "Object").slice(0, -1).replace(/^\[(.*)\]$/, "$1") : prefix(name, tag, "Object").slice(0, -1)}]`, "special");
  depth++; ctx.seen.push(v); ctx.current = depth;
  let out;
  try { out = items(ctx, v, depth, keys, size); if (items !== moduleItems) for (const k of keys) out.push(property(ctx, v, depth, k, type)); }
  catch (e) { if (e instanceof RangeError || e instanceof InternalError) { if (/call stack|stack overflow/i.test(e.message)) return ctx.stylize(`[${name}: Inspection interrupted prematurely. Maximum call stack size exceeded.]`, "special"); } throw e; }
  if (protoProps !== undefined) out.push(...protoProps);
  if (ctx.circular !== undefined) { const i = ctx.circular.get(v); if (i !== undefined) { const ref = ctx.stylize(`<ref *${i}>`, "special"); if (ctx.compact !== true) base = base === "" ? ref : `${ref} ${base}`; else braces[0] = `${ref} ${braces[0]}`; } }
  ctx.seen.pop();
  if (ctx.sorted) { const f = ctx.sorted === true ? undefined : ctx.sorted; if (type === OBJECT) out.sort(f); else if (keys.length > 1) out.splice(out.length - keys.length, keys.length, ...out.slice(out.length - keys.length).sort(f)); }
  const res = reduce(ctx, out, base, braces, type, depth, v); ctx.budget += res.length; if (ctx.budget > 2 ** 27) ctx.depth = -1; return res;
}
const InternalError = G.InternalError ?? RangeError;
function property(ctx, o, depth, k, type, d, original = o) {
  let s, gap = " ";
  d ??= descriptor(o, k) ?? { value: ArrayBuffer.isView(o) && k.startsWith("byte") ? N.raw(o)[k] : o[k], configurable: true, enumerable: false, internal: true };
  if (d.value !== undefined) {
    const n = ctx.compact !== true || type !== OBJECT ? 2 : 3; ctx.level += n; s = format(ctx, d.value, depth);
    if (n === 3 && ctx.breakLength < N.textWidth(ctx.colors ? strip(s) : s)) gap = `\n${" ".repeat(ctx.level)}`; ctx.level -= n;
  } else if (d.get !== undefined) {
    const label = d.set !== undefined ? "Getter/Setter" : "Getter", st = ctx.stylize, g = ctx.getters;
    if (g && (g === true || g === "get" && d.set === undefined || g === "set" && d.set !== undefined)) {
      try {
        const v = apply(d.get, original, []); ctx.level += 2;
        if (v === null) s = `${st(`[${label}:`, "special")} ${st("null", "null")}${st("]", "special")}`;
        else if (typeof v === "object") s = `${st(`[${label}]`, "special")} ${format(ctx, v, depth)}`;
        else s = `${st(`[${label}:`, "special")} ${typeof v === "function" ? format(ctx, v, depth) : primitive(st, v, ctx)}${st("]", "special")}`;
        ctx.level -= 2;
      } catch (e) { s = `${st(`[${label}:`, "special")} <Inspection threw (${e == null ? e : e.message})>${st("]", "special")}`; }
    } else s = st(`[${label}]`, "special");
  } else s = d.set !== undefined ? ctx.stylize("[Setter]", "special") : ctx.stylize("undefined", "undefined");
  if (type === ITEM) return s;
  let key;
  if (typeof k === "symbol") key = ctx.stylize(symText(k), "symbol"); else if (k === "__proto__") key = "['__proto__']";
  else if (d.enumerable === false) key = k; else if (/^[a-zA-Z_][a-zA-Z_0-9]*$/.test(k)) key = ctx.stylize(k, "name"); else key = ctx.stylize(escape(k), "string");
  if (d.enumerable === false) { key = `[${key}]`; if (d.internal) key = ctx.stylize(key, "string"); }
  return `${key}:${gap}${s}`;
}

/* ---------- content ---------- */
function arrayItems(ctx, a, depth) {
  const out = [], len = Math.min(Math.max(0, ctx.maxArrayLength), a.length), empty = n => ctx.stylize(`<${n} empty item${n > 1 ? "s" : ""}>`, "undefined");
  let i = 0;
  for (; i < len; i++) { if (!hasOwn(a, i)) break; out.push(property(ctx, a, depth, `${i}`, ITEM)); }
  if (i === len) { if (a.length > len) out.push(more(a.length - len)); return out; }
  for (const k of keysOf(a)) {
    if (!isIndex(k) || out.length >= len) break; if (+k < i) continue;
    if (+k > i) { out.push(empty(k - i)); i = +k; if (out.length === len) break; }
    out.push(property(ctx, a, depth, k, ITEM)); i++;
  }
  const rest = a.length - i; if (out.length !== len) { if (rest > 0) out.push(empty(rest)); } else if (rest > 0) out.push(more(rest)); return out;
}
function typedItems(ctx, a, depth, keys, size) {
  const max = Math.min(Math.max(0, ctx.maxArrayLength), size), out = [], f = size > 0 && typeof a[0] === "bigint" ? bigint : number;
  for (let i = 0; i < max; i++) out.push(f(ctx.stylize, a[i], ctx.numericSeparator)); if (size > max) out.push(more(size - max));
  if (ctx.showHidden) { ctx.level += 2; for (const k of ["BYTES_PER_ELEMENT", "length", "byteLength", "byteOffset", "buffer"]) out.push(`[${k}]: ${format(ctx, a[k], depth, true)}`); ctx.level -= 2; }
  return out;
}
function limited(ctx, size, each) { const max = Math.min(Math.max(0, ctx.maxArrayLength), size), out = []; ctx.level += 2; let i = 0; each(s => { if (i++ < max) out.push(s()); }); if (size > max) out.push(more(size - max)); ctx.level -= 2; return out; }
const setItems = (ctx, o, depth, keys, size) => limited(ctx, size, add => setEach(o, v => add(() => format(ctx, v, depth))));
const mapItems = (ctx, o, depth, keys, size) => limited(ctx, size, add => mapEach(o, (v, k) => add(() => `${format(ctx, k, depth)} => ${format(ctx, v, depth)}`)));
// as in Bun, util.inspect shows the whole collection, including what the iterator has already passed
const restItems = (ctx, o, depth) => { const a = N.iteratorRest(o, false, true); return limited(ctx, a.length, add => a.forEach(v => add(() => format(ctx, v, depth)))); };
const pairItems = (ctx, o, depth) => { const a = N.iteratorRest(o, false, true); return limited(ctx, a.length, add => a.forEach(p => add(() => reduce(ctx, [format(ctx, p[0], depth), format(ctx, p[1], depth)], "", ["[", "]"], EXTRAS, depth, p)))); };
function bufferItems(ctx, b) {
  let a; try { a = new Uint8Array(b); } catch { return [ctx.stylize("(detached)", "special")]; }
  const n = Math.min(Math.max(0, ctx.maxArrayLength), a.length), rest = a.length - n; let s = ""; for (let i = 0; i < n; i++) s += (i ? " " : "") + a[i].toString(16).padStart(2, "0");
  if (rest > 0) s += ` ... ${rest} more byte${rest > 1 ? "s" : ""}`; return [`${ctx.stylize("[Uint8Contents]", "special")}: <${s}>`];
}
function promiseItems(ctx, p, depth) {
  const state = N.promiseState(p); if (state === 0) return [ctx.stylize("<pending>", "special")];
  ctx.level += 2; const s = format(ctx, N.promiseResult(p), depth); ctx.level -= 2; return [state === 2 ? `${ctx.stylize("<rejected>", "special")} ${s}` : s];
}
function moduleItems(ctx, o, depth, keys) {
  return keys.map(k => { try { return property(ctx, o, depth, k, OBJECT); } catch (e) { if (!(e instanceof ReferenceError)) throw e; return `${typeof k === "symbol" ? symText(k) : k}: ${ctx.stylize("<uninitialized>", "special")}`; } });
}
function error(e, name, tag, ctx, keys) {
  let own, first; try { own = e.stack; } catch {} first = typeof own === "string" && own ? N.errorStack(e, own) : errorText(e); let s = named(first, name, e.name != null ? String(e.name) : "Error", tag);
  if (!ctx.showHidden && keys.length) for (const k of ["name", "message", "stack"]) { const i = keys.indexOf(k); if (i !== -1 && (typeof e[k] !== "string" || s.includes(e[k]) || first.includes(e[k]))) keys.splice(i, 1); }
  if ("cause" in e && !keys.includes("cause") && hasOwn(e, "cause")) keys.push("cause");
  if (Array.isArray(descriptor(e, "errors")?.value) && !keys.includes("errors")) keys.push("errors");
  const at = s.indexOf("\n    at"); if (at === -1) s = `[${s}]`;
  if (ctx.level) s = s.replaceAll("\n", `\n${" ".repeat(ctx.level)}`); return s;
}

// Puts the class name on the first line, when it is a different one: "My [Error]: text".
function named(s, ctor, name, tag) {
  let n = name.length;
  if (ctor === null || name.endsWith("Error") && s.startsWith(name) && (s.length === n || s[n] === ":" || s[n] === "\n")) {
    let fallback = "Error";
    if (ctor === null) { const m = /^([A-Z][a-z_ A-Z0-9[\]()-]+)(?::|\n\s+at)/.exec(s) || /^([a-z_A-Z0-9-]*Error)$/.exec(s); fallback = m?.[1] ?? ""; n = fallback.length; fallback ||= "Error"; }
    const p = prefix(ctor, tag, fallback).slice(0, -1);
    if (name !== p) s = p.includes(name) ? n === 0 ? `${p}: ${s}` : p + s.slice(n) : `${p} [${name}]${s.slice(n)}`;
  } else if (!s.includes(name)) { const m = /^([A-Z][a-z_ A-Z0-9[\]()-]+)(?::|\n\s+at)/.exec(s); if (m) s = name + s.slice(m[1].length); }
  return s;
}

/* ---------- lines ---------- */
const below = (ctx, out, start, base) => { let n = out.length + start; if (n + out.length > ctx.breakLength) return false; for (const s of out) { n += ctx.colors ? strip(s).length : s.length; if (n > ctx.breakLength) return false; } return base === "" || !base.includes("\n"); };
function reduce(ctx, out, base, braces, type, depth, value) {
  if (ctx.compact !== true) {
    if (typeof ctx.compact === "number" && ctx.compact >= 1) {
      const n = out.length; if (type === EXTRAS && n > 6) out = columns(ctx, out, value);
      if (ctx.current - depth < ctx.compact && n === out.length && below(ctx, out, out.length + ctx.level + braces[0].length + base.length + 10, base)) { const s = out.join(", "); if (!s.includes("\n")) return `${base ? `${base} ` : ""}${braces[0]} ${s} ${braces[1]}`; }
    }
    const nl = `\n${" ".repeat(ctx.level)}`; return `${base ? `${base} ` : ""}${braces[0]}${nl}  ${out.join(`,${nl}  `)}${nl}${braces[1]}`;
  }
  if (below(ctx, out, 0, base)) return `${braces[0]}${base ? ` ${base}` : ""} ${out.join(", ")} ${braces[1]}`;
  const pad = `\n${" ".repeat(ctx.level)}`; return `${braces[0]}${base === "" && braces[0].length === 1 ? " " : `${base ? ` ${base}` : ""}${pad}  `}${out.join(`,${pad}  `)} ${braces[1]}`;
}
function columns(ctx, out, value) {
  let total = 0, max = 0, n = out.length; if (ctx.maxArrayLength < out.length) n--;
  const len = []; for (let i = 0; i < n; i++) { const l = ctx.colors ? strip(out[i]).length : out[i].length; len.push(l); total += l + 2; if (max < l) max = l; }
  const wide = max + 2; if (!(wide * 3 + ctx.level < ctx.breakLength && (total / wide > 5 || max <= 6))) return out;
  const biased = Math.max(wide - 3 - Math.sqrt(wide - total / out.length), 1), count = Math.min(Math.round(Math.sqrt(2.5 * biased * n) / biased), Math.floor((ctx.breakLength - ctx.level) / wide), ctx.compact * 4, 15);
  if (count <= 1) return out;
  const rows = [], widths = []; for (let i = 0; i < count; i++) { let w = 0; for (let j = i; j < n; j += count) if (len[j] > w) w = len[j]; widths.push(w + 2); }
  const start = value === undefined || !out.some((_, i) => typeof value[i] !== "number" && typeof value[i] !== "bigint");
  for (let i = 0; i < n; i += count) {
    const end = Math.min(i + count, n); let s = "", j = i;
    for (; j < end - 1; j++) { const w = widths[j - i] + out[j].length - len[j]; s += start ? `${out[j]}, `.padStart(w) : `${out[j]}, `.padEnd(w); }
    rows.push(s + (start ? out[j].padStart(widths[j - i] + out[j].length - len[j] - 2) : out[j]));
  }
  if (ctx.maxArrayLength < out.length) rows.push(out[n]); return rows;
}

/* ---------- format ---------- */
function ownText(v) {   // an object whose toString was written by the program
  if (hasOwn(v, "toString") || hasOwn(v, Symbol.toPrimitive)) return true; if (typeof v.toString !== "function") return false;
  let p = v; do { p = getPrototypeOf(p); if (p === null) return false; } while (!hasOwn(p, "toString"));
  const d = descriptor(p, "constructor"); return d !== undefined && typeof d.value === "function" && !builtin.has(d.value.name);
}
function formatWithOptions(options, ...args) {
  if (options === null || typeof options !== "object") throw E.arg("inspectOptions", "of type object", options);
  return formatArgs(options, args);
}
const json = v => { try { return JSON.stringify(v); } catch (e) { if (e instanceof TypeError && /c(ircular|yclic)/i.test(e.message)) return "[Circular]"; throw e; } };
function formatArgs(options, args) {
  const first = args[0], show = (v, o) => inspect(v, { ...options, ...o }); let i = 0, s = "", gap = "";
  if (typeof first === "string") {
    if (args.length === 1) return first;
    let last = 0;
    for (let p = 0; p < first.length - 1; p++) if (first[p] === "%") {
      const c = first[++p];
      if (i + 1 !== args.length) {
        let t; const v = args[i + 1];
        switch (c) {
          case "s": t = typeof v === "number" ? number(plain, v, false) : typeof v === "bigint" ? bigint(plain, v, false) : typeof v !== "object" || v === null || ownText(v) ? String(v) : show(v, { depth: 0, colors: false, compact: 3 }); i++; break;
          case "j": t = json(v); i++; break;
          case "d": t = typeof v === "bigint" ? bigint(plain, v, false) : typeof v === "symbol" ? "NaN" : number(plain, Number(v), false); i++; break;
          case "O": t = show(v); i++; break;
          case "o": t = show(v, { showHidden: true, showProxy: true, depth: 4 }); i++; break;
          case "i": t = typeof v === "bigint" ? bigint(plain, v, false) : typeof v === "symbol" ? "NaN" : number(plain, parseInt(v), false); i++; break;
          case "f": t = typeof v === "symbol" ? "NaN" : number(plain, parseFloat(v), false); i++; break;
          case "c": t = ""; i++; break;
          case "%": s += first.slice(last, p); last = p + 1; continue;
          default: continue;
        }
        if (last !== p - 1) s += first.slice(last, p - 1); s += t; last = p + 1;
      } else if (c === "%") { s += first.slice(last, p); last = p + 1; }
    }
    if (last !== 0) { i++; gap = " "; if (last < first.length) s += first.slice(last); }
  }
  for (; i < args.length; i++) { const v = args[i]; s += gap; s += typeof v !== "string" ? show(v) : v; gap = " "; }
  return s;
}
function formatText(...args) { return formatArgs({}, args); }
Object.defineProperty(formatText, "name", { value: "format" });
return { inspect, format: formatText, formatWithOptions, strip };
})
