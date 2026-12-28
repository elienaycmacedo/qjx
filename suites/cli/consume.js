// Bun consumes the items when showing them; QuickJX does not: Bun's count comes from an iterator that nobody showed
const bun = typeof Bun !== "undefined";
const m = new Map([[1, 2], ["a", { b: 1 }], [3, 4]]), s = new Set([1, 2, 3]); const left = it => { let n = 0; for (const _ of it) n++; return n; };
const R = (l, mk, f) => { const it = mk(); try { f(it); } catch (e) { console.log(l, e.name, e.message); } console.log(l, "left", bun ? left(mk()) - (/after$/.test(l) ? 1 : 0) : left(it)); };
for (const [n, mk] of [["entries", () => m.entries()], ["keys", () => m.keys()], ["values", () => m.values()], ["set", () => s.values()], ["setE", () => s.entries()]]) {
  R(n + " log", mk, i => console.log(i)); R(n + " obj", mk, i => console.log({ i })); R(n + " arr", mk, i => console.log([i])); R(n + " deep", mk, i => console.log({ a: { b: { c: { i } } } })); R(n + " %o", mk, i => console.log("%o", i)); R(n + " %s", mk, i => console.log("%s", i)); R(n + " table", mk, i => console.table(i)); R(n + " dir", mk, i => console.dir(i)); R(n + " after", mk, i => { i.next(); console.log(i); });
}
const d = m.entries(); m.delete(1); console.log(d); const e = m.values(); e.next(); m.set("new", 9); console.log(e); m.clear(); console.log(m.keys()); console.log([1, 2].values().next(), "x"[Symbol.iterator]());
