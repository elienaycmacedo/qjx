// An Error goes to the Worker and back as in Bun's structuredClone: the type by its name, message and stack; nothing else goes
import * as os from 'qjs:os';
const parent = os.Worker.parent, show = e => [e?.constructor?.name, e?.name, e?.message, Object.getOwnPropertyNames(e).join(), typeof e?.stack, /clone\.js/.test(e?.stack), e?.cause, e?.errors].map(String).join(" ");
if (parent) parent.onmessage = e => { if (e.data === 0) parent.onmessage = null; else parent.postMessage(e.data.k ? { k: e.data.k + " " + show(e.data.e), e: e.data.e } : e.data); };
else {
  class Mine extends TypeError { constructor(m) { super(m); this.name = "Mine"; this.extra = 1; } }
  const m = new Error("m"), o = new Error("obj"), g = new Error("get"), p = new Error("p"), nm = new Error("nm"), w = new os.Worker("clone.js"), same = new Error("same");
  delete m.message; o.message = { toString: () => "conv" }; Object.defineProperty(g, "message", { get: () => "g" }); Object.setPrototypeOf(p, null); nm.name = "SyntaxError";
  w.onmessage = ({ data: d }) => { if (d.a) { print("same", d.a === d.b, d.a instanceof Error); w.onmessage = null; } else print(d.k, "|", show(d.e)); };
  for (const [k, e] of Object.entries({ base: new Error("e", { cause: 1 }), type: new TypeError("t"), agg: new AggregateError([1], "a"), sub: new Mine("s"), nomsg: m, empty: new RangeError(), objmsg: o, getmsg: g, nullproto: p, nm })) w.postMessage({ k, e });
  const r = v => { try { w.postMessage(v); return "sent"; } catch (e) { return e.name; } }, x = new Error("x"); Object.defineProperty(x, "name", { get() { throw new RangeError("from getter"); } });
  print(r(Symbol()), r([Symbol.iterator]), r(Object(Symbol())), r(() => 1), r(new WeakMap()), r(x));
  w.postMessage({ a: same, b: same }); w.postMessage(0);
}
