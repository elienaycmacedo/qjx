// bug 33
const t = setTimeout(() => console.log("NAO"), 5), i = setInterval(() => console.log("NAO"), 5), m = setImmediate(() => console.log("NAO"));
for (const x of [t, i, m]) console.log(typeof x[Symbol.dispose], JSON.stringify(x[Symbol.dispose].name), x[Symbol.dispose].length, x[Symbol.dispose](), x[Symbol.dispose]());
console.log(t.hasRef(), t._destroyed, i._destroyed, m._destroyed); { using z = setTimeout(() => console.log("NAO"), 1); using y = setImmediate(() => console.log("NAO")); } setTimeout(() => console.log("fim"), 200);
