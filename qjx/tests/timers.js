// Timers globais, como no Bun
const t = setTimeout((a, b) => console.log("t", a, b), 5, 1, 2); console.log(typeof t, t.hasRef(), typeof +t, setTimeout.length, clearTimeout.name);
setTimeout(() => console.log("NAO"), 1e6).unref(); let n = 0; const i = setInterval(() => { console.log("i"); if (++n === 2) clearInterval(i); }, 3); clearTimeout(setTimeout(() => console.log("NAO"), 1)); clearTimeout(+setTimeout(() => console.log("NAO"), 1)); clearTimeout(undefined); clearInterval(null);
for (const f of [() => setTimeout(), () => setTimeout(1)]) try { f(); } catch (e) { console.log(e.name, e.message); }
setTimeout(() => console.log("30"), 30); setTimeout(() => { console.log("20"); Promise.resolve().then(() => console.log("job")); }, 20); const d = Date.now(); while (Date.now() - d < 45); setTimeout(() => console.log("fim"), 1);
