// Spreading a primitive into an object: only a string has something to copy, one key per UTF-16 unit.
const j = v => console.log(JSON.stringify(v), Object.keys(v).join()), s = "ab";
j({ ...s }); j({ a: 1, ..."ab", z: 2 }); j({ ...[1, 2, 3], ..."ab" }); j({ ..."ab", ...[9] }); j({ 5: 1, 1: "x", ..."ab" }); j({ ..."" }); j({ ..."😀é" });
for (const v of [1, NaN, true, false, null, undefined, 5n, Symbol("x")]) console.log(Object.keys({ a: 1, ...v }).join());
j({ ...new String("ab") }); j({ ...Object.assign(new String("ab"), { k: 1 }) }); j(Object.assign({}, "ab", 5, "c"));
let rope = ""; for (let i = 0; i < 3000; i++) rope += "x" + i; const big = { ...rope }; console.log(Object.keys(big).length === rope.length, big[0], big[rope.length - 1], Object.values(big).join("") === rope); const pair = rope.slice(5) + rope; console.log(Object.keys({ ...pair }).length === pair.length);
{ const { ...r } = "abc"; j(r); } { const { 0: a, ...r } = "abc"; console.log(a); j(r); } { const { length, ...r } = "abc"; console.log(length); j(r); } { const { ...r } = 5; j(r); } { let r; ({ ...r } = "xy"); j(r); } ((({ ...r }) => j(r))("pq"));
for (const v of [null, undefined]) try { const { ...r } = v; j(r); } catch (e) { console.log(e.name); }
const o = { ..."ab" }; o[0] = "z"; delete o[1]; j(o); console.log(JSON.stringify(Object.getOwnPropertyDescriptor({ ..."q" }, 0)));
String.prototype.extra = 1; j({ ..."a" }); delete String.prototype.extra; let n = 0; Object.defineProperty(Object.prototype, "0", { set() { n++; }, configurable: true }); console.log(Object.keys({ ..."a" }).join(), n); delete Object.prototype[0];
for (let i = 0; i < 2000; i++) ({ ..."abcdef" + i });
