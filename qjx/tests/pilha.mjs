const p = (k, e) => console.log(k + "\n" + String(e.stack).replace(/\(?[A-Z]:[^\n]*[\\/]/g, m => m[0] === "(" ? "(" : ""));
p("topo", new Error("a"));
function f() { return new Error("b"); }
p("funcao", f());
class K { constructor() { this.e = new Error("e"); } m() { return new Error("m"); } static s() { return new Error("s"); } get g() { return new Error("g"); } }
p("new", new K().e); p("metodo", new K().m()); p("static", K.s()); 
p("objeto", { z() { return new Error("z"); } }.z());
async function as() { await 0; return new Error("as"); }
as().then(e => { p("async", e); setTimeout(() => p("timer", new Error("t")), 1); });
class Q { static { p("static", new Error("b")); } }
p("await", (await 0, new Error("tla")));
