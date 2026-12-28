// bugs 38 and 39
const T = f => { try { return f(); } catch (e) { return e.name + ": " + e.message; } };
for (const k of ["count", "countReset", "time", "timeEnd", "timeLog", "group", "timeStamp", "profile", "profileEnd", "log", "assert"]) console.log(k, T(() => console[k](Symbol("x")))); console.groupEnd();
for (const k of ["count", "countReset", "time", "timeEnd", "timeLog"]) console.log(k, T(() => console[k]({ toString() { throw new RangeError("ts"); } })));
for (const c of ["a", 1, null, undefined, {}, { length: 1, 0: "a" }, new Set(["a"]), true, Symbol("q"), () => 1, [], ["a"], [1], ["zz"]]) console.log(String(c), T(() => console.table([{ a: 1, b: 2 }], c)));
console.log(T(() => console.table(5, 5)), T(() => console.table(null, 1)), T(() => console.table("x")));
