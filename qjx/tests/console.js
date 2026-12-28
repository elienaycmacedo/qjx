// console.Console
const { Console } = console; const out = []; const mk = n => ({ write(s) { out.push([n, s]); return true; }, on() {}, once() {}, removeListener() {}, listenerCount() { return 0; } });
const c = new Console(mk("o"), mk("e")), c2 = Console({ stdout: mk("O"), inspectOptions: { depth: 0 }, groupIndentation: 4 });
console.log(Object.keys(c).join(), c instanceof Console, Console.prototype === c.__proto__, Object.getOwnPropertyNames(Console.prototype).join());
const o = { a: { b: { c: { d: 1 } } } };
for (const x of [c, c2]) { x.log(o, "s", 1); x.log("%s:%d", "a", 2, o); x.error(o); x.warn("w"); x.info("i"); x.debug("d"); x.dir(o, { depth: 0 }); x.dirxml(1, o); x.group("g", 1); x.log("x\ny"); x.groupCollapsed("h"); x.log(1); x.groupEnd(); x.groupEnd(); x.log("outside"); x.count(); x.count("k"); x.countReset(); x.count(); x.assert(true, 1); x.assert(false); x.assert(false, "m %s", 1); x.assert(false, o); x.table([{ a: 1, b: "x" }, { a: 2 }]); x.table([[1, 2]], [0]); x.table(5); x.table(new Map([[1, 2]])); x.table(new Set([1])); }
for (const l of out) console.log(JSON.stringify(l));
const T = f => { try { return f(); } catch (e) { return e.code + ": " + e.message; } }; console.log(T(() => new Console()), T(() => new Console({})), T(() => new Console(mk(1), 5)), T(() => new Console({ stdout: mk(1), colorMode: "x" })));
const l = c.log; l("detached"); console.log(out.at(-1)); out.length = 0; c.time("t"); c.timeLog("t", 1); c.timeEnd("t"); console.log(out.map(x => x[0] + x[1].replace(/[\d.]+ms/, "T").replace(/\(?[A-Z]:.*[\\/]/g, "")).join(""));
