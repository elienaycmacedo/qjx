const o = { a: { b: { c: { d: { e: { f: 1 } } } } } };
for (const d of [null, undefined, Infinity, -1, 0, 1, 2, 3, "1", NaN, 1.5]) { console.log("#", String(d)); console.dir(o, { depth: d }); }
console.dir(undefined); console.dir(null, null); console.dir("a\n", 5); console.dir([[[[1]]]], { depth: 1 }); console.dir(new Map([["k", { a: { b: 1 } }]]), { depth: 1 }); console.dir(() => 1); console.dir("%s", 1); console.dirxml("%s", 1); console.dirxml({ a: 1 }, { b: 2 });
const z = { a: { b: { c: { d: 1 } } } };
console.dir(z); console.dir("txt"); console.dir(1, 2, 3); console.dir(); console.dirxml(); console.dirxml(z, 1, "t"); console.profile("p"); console.profileEnd("p"); console.timeStamp("t"); console.log(console.clear(), console.record(), console.screenshot(), console.recordEnd()); console.group("g"); console.dir(z); console.groupEnd();
for (const k of ["trace","dir","dirxml","clear","profile","profileEnd","timeStamp","takeHeapSnapshot","record","recordEnd","screenshot"]) console.log(k, typeof console[k], console[k].name);
