const t = setTimeout(() => console.log("t rodou"), 5); clearTimeout(t); console.log("clear", t.hasRef(), t._destroyed, t.refresh() === t, t.hasRef(), t.ref() === t, t.hasRef());
const c = setTimeout(() => console.log("c rodou"), 5); c.close(); c.refresh(); console.log("close", c.hasRef());
let n = 0; const r = setTimeout(() => { console.log("r", ++n, r.hasRef(), r._destroyed); if (n < 3) r.refresh(); setTimeout(() => console.log("apos", n, r.hasRef(), r._destroyed), 1); }, 5);
const i = setInterval(() => { console.log("i"); clearInterval(i); i.refresh(); console.log(i.hasRef()); }, 5);
const u = setTimeout(() => {}, 5); console.log(u.hasRef(), u.unref().hasRef(), u.refresh().hasRef(), u.ref().hasRef());
const z = setTimeout(() => console.log("z"), 5); setTimeout(() => { console.log("z ref", z.hasRef()); z.refresh(); }, 200);
