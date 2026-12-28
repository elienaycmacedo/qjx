const a = setImmediate(() => {}), t = [];
console.log(a.hasRef(), a._destroyed, a.unref() === a, a.hasRef(), a.ref() === a, a.hasRef(), Object.keys(a)); clearImmediate(a); console.log(a._destroyed, a.hasRef());
const b = setImmediate(() => { console.log("body", b._destroyed, b.hasRef()); setTimeout(() => console.log("after", b._destroyed, b.hasRef()), 5); });
for (const f of [() => setImmediate(), () => setImmediate(1)]) try { f(); } catch (e) { console.log(e.name, e.code, e.message); }
clearImmediate(undefined); clearTimeout(setImmediate(() => console.log("NOT"))); clearImmediate(setTimeout(() => console.log("NOT t"), 1));
let n = 0; const T = setTimeout(() => { n = 1e9; console.log("timer with endless immediates"); }, 30); (function g() { if (n++ < 1e8) setImmediate(g); })();
