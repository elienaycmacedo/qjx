// bug 45
const t = setTimeout(() => {}, 1000), im = setImmediate(() => {}), i = setInterval(() => {}, 1000);
for (const x of [t, im, i]) { const p = Object.getPrototypeOf(x); console.log(Object.prototype.toString.call(x), x[Symbol.toStringTag], JSON.stringify(Object.getOwnPropertyDescriptor(p, Symbol.toStringTag)), p.constructor.name, Object.getOwnPropertySymbols(p).map(String).sort().join(), x); }
clearTimeout(t); clearImmediate(im); clearInterval(i);
