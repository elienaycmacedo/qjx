// Error vai ao Worker e volta como no structuredClone do Bun: tipo pelo name, message e stack; o resto nao vai
import * as os from 'qjs:os';
const pai = os.Worker.parent, mostra = e => [e?.constructor?.name, e?.name, e?.message, Object.getOwnPropertyNames(e).join(), typeof e?.stack, /clona\.js/.test(e?.stack), e?.cause, e?.errors].map(String).join(" ");
if (pai) pai.onmessage = e => { if (e.data === 0) pai.onmessage = null; else pai.postMessage(e.data.k ? { k: e.data.k + " " + mostra(e.data.e), e: e.data.e } : e.data); };
else {
  class Meu extends TypeError { constructor(m) { super(m); this.name = "Meu"; this.extra = 1; } }
  const m = new Error("m"), o = new Error("obj"), g = new Error("get"), p = new Error("p"), nm = new Error("nm"), w = new os.Worker("clona.js"), mesmo = new Error("mesmo");
  delete m.message; o.message = { toString: () => "conv" }; Object.defineProperty(g, "message", { get: () => "g" }); Object.setPrototypeOf(p, null); nm.name = "SyntaxError";
  w.onmessage = ({ data: d }) => { if (d.a) { print("mesmo", d.a === d.b, d.a instanceof Error); w.onmessage = null; } else print(d.k, "|", mostra(d.e)); };
  for (const [k, e] of Object.entries({ base: new Error("e", { cause: 1 }), type: new TypeError("t"), agg: new AggregateError([1], "a"), sub: new Meu("s"), semmsg: m, vazio: new RangeError(), objmsg: o, getmsg: g, nulo: p, nm })) w.postMessage({ k, e });
  const r = v => { try { w.postMessage(v); return "foi"; } catch (e) { return e.name; } }, x = new Error("x"); Object.defineProperty(x, "name", { get() { throw new RangeError("do getter"); } });
  print(r(Symbol()), r([Symbol.iterator]), r(Object(Symbol())), r(() => 1), r(new WeakMap()), r(x));
  w.postMessage({ a: mesmo, b: mesmo }); w.postMessage(0);
}
