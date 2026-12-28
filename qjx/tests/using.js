// bug 33
const t = setTimeout(() => console.log("NOT"), 5), i = setInterval(() => console.log("NOT"), 5), m = setImmediate(() => console.log("NOT"));
for (const x of [t, i, m]) console.log(typeof x[Symbol.dispose], JSON.stringify(x[Symbol.dispose].name), x[Symbol.dispose].length, x[Symbol.dispose](), x[Symbol.dispose]());
console.log(t.hasRef(), t._destroyed, i._destroyed, m._destroyed); { using z = setTimeout(() => console.log("NOT"), 1); using y = setImmediate(() => console.log("NOT")); } setTimeout(() => console.log("end"), 200);
