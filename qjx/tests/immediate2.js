setTimeout(() => { console.log("t1"); setImmediate(() => console.log("i from t1")); Promise.resolve().then(() => console.log("job t1")); }, 1); setTimeout(() => console.log("t2"), 2);
setImmediate(() => { console.log("i1"); setImmediate(() => console.log("i3")); Promise.resolve().then(() => console.log("job i1")); }); setImmediate((x, y) => console.log("i2", x, y), 1, 2);
const d = Date.now(); while (Date.now() - d < 20);
