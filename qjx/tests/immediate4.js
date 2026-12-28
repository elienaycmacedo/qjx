// bug 42: on the first turn, the setTimeout(0) of the main code comes before the nested setImmediate
const l = []; const p = s => l.push(s);
setImmediate(() => { p("i1"); setImmediate(() => { p("i1a"); setImmediate(() => p("i1b")); }); setTimeout(() => p("ti"), 0); Promise.resolve().then(() => p("m")); });
setImmediate(() => p("i2")); setTimeout(() => p("t0"), 0); setTimeout(() => p("t60"), 60); let n = 0; const v = setInterval(() => { if (!n++) p("v"); }, 1);
setTimeout(() => { clearInterval(v); console.log(l.filter(x => x !== "ti").join(), l.includes("ti")); }, 150);
