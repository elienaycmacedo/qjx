// console.Console: the Node console over streams (or any object with write), with the util.inspect format. The global console is another one: console.c.
(function (N, G, global) {
"use strict";
const { classOf } = N, made = new WeakSet([global]), isMade = made.has.bind(made), inspect = (...a) => N.inspector().inspect(...a), formatWithOptions = (...a) => N.inspector().formatWithOptions(...a), { keys, defineProperty, hasOwn, getPrototypeOf: getProto } = Object, { isArray } = Array, nothing = () => {};
const hide = (o, k, value) => defineProperty(o, k, { value, writable: true, configurable: true });
const time = ms => {
  if (ms < 1000) return `${Number(ms.toFixed(3))}ms`;
  let s = ms / 1000, m = 0, h = 0; if (s < 60) return `${s.toFixed(3)}s`;
  m = Math.floor(s / 60); s %= 60; if (m >= 60) { h = Math.floor(m / 60); m %= 60; }
  const two = v => String(v).padStart(2, "0"); return h ? `${h}:${two(m)}:${two(Math.floor(s))} (h:mm:ss)` : `${m}:${s.toFixed(3).padStart(6, "0")} (m:ss.mmm)`;
};
const warn = text => { if (typeof G.process?.emitWarning === "function") G.process.emitWarning(text); else N.write(2, `Warning: ${text}\n`); };
const grid = (head, columns) => {
  const rows = Math.max(...columns.map(c => c.length)), wide = head.map((h, i) => Math.max(N.textWidth(h), ...Array.from(columns[i], c => N.textWidth(c ?? ""))) + 2);
  const row = cells => "│" + cells.map((c, i) => { const free = wide[i] - N.textWidth(c), left = Math.floor(free / 2); return " ".repeat(left) + c + " ".repeat(free - left); }).join("│") + "│\n";
  const bar = (a, b, c) => a + wide.map(n => "─".repeat(n)).join(b) + c; let s = bar("┌", "┬", "┐") + "\n" + row(head) + bar("├", "┼", "┤") + "\n";
  for (let i = 0; i < rows; i++) s += row(columns.map(c => c[i] ?? "")); return s + bar("└", "┴", "┘");
};
const methods = {
  log(...a) { this.out(a); }, info(...a) { this.out(a); }, debug(...a) { this.out(a); }, warn(...a) { this.err(a); }, error(...a) { this.err(a); },
  dir(v, options) { this.put(this.stdout, inspect(v, { customInspect: false, ...this.options(this.stdout), ...options })); },
  time(l = "default") { l = `${l}`; if (this.times.has(l)) warn(`Label '${l}' already exists for console.time()`); else this.times.set(l, N.now()); },
  timeEnd(l = "default") { l = `${l}`; if (this.lap("timeEnd", l, [])) this.times.delete(l); },
  timeLog(l = "default", ...a) { this.lap("timeLog", `${l}`, a); },
  trace: function trace(...a) { const e = {}; Error.captureStackTrace(e, this.above); const s = String(e.stack), i = s.indexOf("\n"), text = formatWithOptions(this.options(this.stderr), ...a); this.put(this.stderr, `Trace${text ? ": " + text : ""}${i < 0 ? "" : s.slice(i)}`); },
  assert(ok, ...a) { if (ok) return; if (typeof a[0] === "string") a[0] = `Assertion failed: ${a[0]}`; else a.unshift("Assertion failed"); this.err(a); },
  clear() { if (this.stdout.isTTY) this.stdout.write("\x1b[1;1H\x1b[0J"); },
  count(l = "default") { l = `${l}`; const n = (this.counts.get(l) ?? 0) + 1; this.counts.set(l, n); this.out([`${l}: ${n}`]); },
  countReset(l = "default") { l = `${l}`; if (!this.counts.delete(l)) warn(`Count for '${l}' does not exist`); },
  group(...a) { if (a.length) this.out(a); this.indent += " ".repeat(this.step); },
  groupEnd() { this.indent = this.indent.slice(0, this.indent.length - this.step); },
  table(data, columns) {
    if (columns !== undefined && !isArray(columns)) throw N.E.make(TypeError, "ERR_INVALID_ARG_TYPE", 'The "properties" argument must be an instance of Array.');
    if (data === null || typeof data !== "object") return this.out([data]);
    const kind = classOf(data), show = v => inspect(v, { depth: v !== null && typeof v === "object" && !isArray(v) && keys(v).length > 2 ? -1 : 0, maxArrayLength: 3, breakLength: Infinity, ...this.options(this.stdout) });
    const end = (head, cols) => this.out([grid(head, cols)]), numbers = n => Array.from({ length: n }, (_, i) => String(i));
    if (kind === "Map") { const k = [], v = []; Map.prototype.forEach.call(data, (y, x) => { k.push(show(x)); v.push(show(y)); }); return end(["(iteration index)", "Key", "Values"], [numbers(k.length), k, v]); }
    const rest = kind === "Set" ? [...Set.prototype.values.call(data)] : kind === "Map Iterator" || kind === "Set Iterator" ? N.takeIterator(data) : undefined;
    if (rest) return end(["(iteration index)", "Values"], [numbers(rest.length), rest.map(show)]);
    const index = keys(data), values = [], cols = new Map(); let single = false;
    index.forEach((k, i) => {
      const item = data[k], simple = item === null || typeof item !== "object" && typeof item !== "function";
      if (simple) { single = true; values[i] = show(item); }
      for (const c of columns ?? (simple ? [] : keys(item))) { const n = String(c); if (!cols.has(n)) cols.set(n, []); cols.get(n)[i] = simple || !hasOwn(item, c) ? "" : show(item[c]); }
    });
    end(["(index)", ...cols.keys(), ...(single ? ["Values"] : [])], [index, ...cols.values(), ...(single ? [values] : [])]);
  },
  dirxml(...a) { this.out(a); }, groupCollapsed(...a) { methods.group.apply(this, a); },
};
const base = {
  options(stream) { const colors = this.colorMode === "auto" ? !!stream.isTTY && typeof stream.getColorDepth === "function" && stream.getColorDepth() > 2 : this.colorMode; return { colors, ...this.inspectOptions }; },
  out(a) { this.put(this.stdout, formatWithOptions(this.options(this.stdout), ...a)); }, err(a) { this.put(this.stderr, formatWithOptions(this.options(this.stderr), ...a)); },
  put(stream, text) {
    if (this.indent) text = this.indent + text.replaceAll("\n", "\n" + this.indent); text += "\n";
    if (!this.ignore) return void stream.write(text);
    try { if (stream.listenerCount("error") === 0) stream.once("error", nothing); stream.write(text, nothing); } catch (e) { if (/stack|recursion/i.test(e?.message)) throw e; } finally { stream.removeListener("error", nothing); }   // an object with only write requires ignoreErrors: false, as in Bun
  },
  lap(name, l, a) { const t = this.times.get(l); if (t === undefined) { warn(`No such label '${l}' for console.${name}()`); return false; } this.out([`${l}: ${time(N.now() - t)}`, ...a]); return true; },
};
function Console(options, ...more) {
  if (!new.target) return new Console(options, ...more);
  if (!options || typeof options.write === "function") options = { stdout: options, stderr: more[0], ignoreErrors: more[1] };
  const { stdout, stderr = stdout, ignoreErrors = true, colorMode = "auto", inspectOptions, groupIndentation = 2 } = options;
  for (const [name, s] of [["stdout", stdout], ["stderr", stderr]]) if (typeof s?.write !== "function") throw N.E.make(TypeError, "ERR_CONSOLE_WRITABLE_STREAM", `${name} is not a writable stream`);
  if (typeof colorMode !== "boolean" && colorMode !== "auto") throw N.E.value("colorMode", colorMode, "must be one of: 'auto', true, false");
  if (N.E.integer(groupIndentation, "groupIndentation") < 0 || groupIndentation > 1000) throw N.E.range("groupIndentation", ">= 0 && <= 1000", groupIndentation);
  if (inspectOptions !== undefined && (inspectOptions === null || typeof inspectOptions !== "object")) throw N.E.arg("options.inspectOptions", "of type object", inspectOptions);
  const me = { __proto__: base, stdout, stderr, ignore: !!ignoreErrors, colorMode, inspectOptions, step: groupIndentation, indent: "", counts: new Map(), times: new Map() };
  made.add(this); for (const k of keys(methods)) { const f = { [k](...a) { me.above = f; return methods[k].apply(me, a); } }[k]; defineProperty(this, k, { value: f, writable: true, configurable: true, enumerable: true }); }
  hide(this, "_stdout", stdout); hide(this, "_stderr", stderr); defineProperty(this, Symbol.toStringTag, { value: "console", configurable: true });
}
for (const k of keys(methods)) defineProperty(Console.prototype, k, { value: { [k]() {} }[k], writable: true, configurable: true, enumerable: true });
// as in Bun: the global console and whatever inherits from one of them are also accepted, and null throws a TypeError
defineProperty(Console, Symbol.hasInstance, { value: { value(o) { if (o == null) throw new TypeError(`${o} is not an object`); for (let i = o; i !== null && typeof i === "object"; i = getProto(i)) if (i !== global ? isMade(i) : o === global) return true; return false; } }.value });
delete Console.prototype.constructor; defineProperty(Console, "length", { value: 1 });
return Console;
})
