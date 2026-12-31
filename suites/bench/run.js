// Wirch benchmarks: output/bin/wirch suites/bench/run.js [options] [group...]
//
// Runs each group in processes of its own, several rounds, and prints the median of each
// benchmark with its spread (the distance from the fastest to the slowest round, against the
// median). With --base, a second build runs in the same rounds, alternating with the first, so
// that the noise of the machine weighs the same on both; the change is then printed for each
// benchmark, positive when the first build is faster.
//
//   --exe PATH         the build to measure (default: output/bin/wirch)
//   --base PATH        a second build, to compare with in the same rounds
//   --embed PATH       bench-embed of the build (default: output/bin/bench-embed, when it exists)
//   --base-embed PATH  bench-embed of the --base build
//   --rounds N         rounds (default 3)
//   --time MS          time of each measurement in the cases (default 500)
//   --save FILE        write the results as JSON
//   --compare FILE     compare with results saved before by --save
//   --others           also Bellard's QuickJS and quickjs-ng, built by `zig build others` into
//                      output/bin/others/, in the same rounds, in the groups that they can run
//   --list             list the groups and stop
// Groups: see GROUPS below; without any, all of them run. A whole run takes some minutes.
import * as std from "qjs:std";
import * as os from "qjs:os";

const WIN = os.platform === "win32", sep = WIN ? "\\" : "/", EXE = WIN ? ".exe" : "";
const join = (...p) => p.join(sep), exists = p => os.stat(p)[1] === 0;
const here = import.meta.dirname, root = join(here, "..", ".."), tmp = join(here, ".tmp");
if (!exists(tmp)) os.mkdir(tmp);

// child: a file of cases/, run by child.js; micro: quickjs-ng's microbench.js; startup and
// transpile: whole processes, timed from here; embed: bench-embed, the C API.
const GROUPS = [
  { id: "v8", kind: "child", about: "the V8 benchmark suite, version 7 (scores: higher is better)" },
  { id: "micro", kind: "micro", about: "quickjs-ng's microbench.js: calls, arrays, strings, numbers" },
  { id: "regexp", kind: "child", about: "regular expressions" },
  { id: "props", kind: "child", about: "property access: one, four and sixteen object shapes" },
  { id: "builtins", kind: "child", about: "Array.fromAsync, Iterator.zip and Iterator.zipKeyed" },
  { id: "console", kind: "child", about: "console.log and util.inspect" },
  { id: "startup", kind: "startup", about: "starting the engine and quitting" },
  { id: "transpile", kind: "transpile", about: "reading a large TypeScript file and a large JSX file" },
  { id: "embed", kind: "embed", about: "the C API, as another language calls the engine" },
];

// options
const opts = { rounds: 3, time: 500 }, wanted = [];
for (let a = scriptArgs.slice(1), i = 0; i < a.length; i++) {
  const take = () => { if (i + 1 >= a.length) fail(`${a[i]} needs a value`); return a[++i]; };
  switch (a[i]) {
    case "--exe": opts.exe = take(); break;
    case "--base": opts.base = take(); break;
    case "--embed": opts.embed = take(); break;
    case "--base-embed": opts.baseEmbed = take(); break;
    case "--rounds": opts.rounds = Math.max(1, +take() | 0); break;
    case "--time": opts.time = Math.max(10, +take() | 0); break;
    case "--save": opts.save = take(); break;
    case "--compare": opts.compare = take(); break;
    case "--others": opts.others = true; break;
    case "--list": for (const g of GROUPS) print(`${g.id.padEnd(10)} ${g.about}`); std.exit(0);
    default:
      if (a[i].startsWith("-")) fail(`unknown option ${a[i]}`);
      if (!GROUPS.some(g => g.id === a[i])) fail(`unknown group ${a[i]} (see --list)`);
      wanted.push(a[i]);
  }
}
function fail(msg) { std.err.puts(`run.js: ${msg}\n`); std.exit(2); }
const groups = wanted.length ? GROUPS.filter(g => wanted.includes(g.id)) : GROUPS;
const full = p => os.realpath(p)[0] || p;
const exe = full(opts.exe ?? join(root, "output", "bin", "wirch" + EXE));
const embedOf = (given, beside) => given ? full(given) : exists(beside) ? beside : null;
const builds = [{ label: "this", exe, embed: embedOf(opts.embed, join(root, "output", "bin", "bench-embed" + EXE)) }];
if (opts.base) builds.push({ label: "base", exe: full(opts.base), embed: opts.baseEmbed ? full(opts.baseEmbed) : null });
// Bellard's QuickJS and quickjs-ng: the groups of plain JavaScript and startup. QuickJS names its
// modules "std" and "os", so it runs copies of the files whose imports say so.
const OTHER_GROUPS = ["v8", "micro", "regexp", "props", "builtins", "startup"];
if (opts.others) {
  for (const [label, file, plainModules] of [["quickjs", "qjs-quickjs", true], ["quickjs-ng", "qjs-quickjs-ng", false]]) {
    const at = join(root, "output", "bin", "others", file + EXE);
    if (!exists(at)) fail(`no ${label} at ${at}: build it with zig build others`);
    builds.push({ label, exe: full(at), other: true, plainModules });
  }
}
for (const b of builds) if (!exists(b.exe)) fail(`no executable at ${b.exe}`);
const saved = opts.compare ? JSON.parse(std.loadFile(opts.compare) ?? fail(`cannot read ${opts.compare}`)) : null;

// running a program: its output goes to files, read once it ends
let runs = 0;
function run(args, cwd = here) {
  const k = runs++, name = s => join(tmp, `run-${k}.${s}`), fds = [];
  try {
    for (const s of ["out", "err"]) fds.push(os.open(name(s), os.O_WRONLY | os.O_CREAT | os.O_TRUNC));
    const t = os.now();
    const status = os.exec(args, { block: true, cwd, stdout: fds[0], stderr: fds[1] });
    const ms = (os.now() - t) / 1000;
    for (const fd of fds.splice(0)) os.close(fd);
    const text = s => (std.loadFile(name(s)) ?? "").replaceAll("\r\n", "\n");
    return { status, ms, out: text("out"), err: text("err") };
  } finally {
    for (const fd of fds) os.close(fd);
    for (const s of ["out", "err"]) os.remove(name(s));
  }
}
const marked = text => text.split("\n").filter(l => l.startsWith("@bench ")).map(l => JSON.parse(l.slice(7)));

// For QuickJS: copies of child.js, the cases and microbench.js in the scratch folder, with the
// imports of "qjs:std" and "qjs:os" as "std" and "os", and its os.now(), which counts in
// milliseconds and not microseconds, scaled (it has no os.cputime: its times are on the clock);
// made once.
let plain;
function plainCopies() {
  if (plain) return plain;
  const dir = join(tmp, "plain"), cases = join(dir, "cases");
  for (const d of [dir, cases]) if (!exists(d)) os.mkdir(d);
  const copy = (from, to) => std.writeFile(to, std.loadFile(from).replace(/(["'])qjs:(std|os)\1/g, "$1$2$1")
    .replaceAll("os.cputime ?? os.now", "os.cputime ?? (() => os.now() * 1000)"));
  copy(join(here, "child.js"), join(dir, "child.js"));
  for (const f of os.readdir(join(here, "cases"))[0]) if (f.endsWith(".js")) copy(join(here, "cases", f), join(cases, f));
  copy(join(root, "suites", "engine", "tests", "microbench.js"), join(dir, "microbench.js"));
  return plain = dir;
}

// The files of the transpile group, made once: code with types, enums, interfaces and classes
// that runs in no time, so that reading it is most of the work.
function sources() {
  const ts = [], jsx = ["const h = (t, p, ...c) => ({ t, p, c });"];
  for (let i = 0; i < 400; i++) {
    ts.push(`interface Shape${i}<T extends object = {}> { readonly id: number; name?: string; data: T; map<U>(f: (t: T) => U): Shape${i}<U & object>; }`,
      `enum Kind${i} { A = ${i}, B, C = "c${i}" }`,
      `type Pair${i} = [left: number, right: string] | { kind: Kind${i}; value: Pair${i}[] };`,
      `export class Box${i}<T> implements Partial<Shape${i}<{ v: T }>> {`,
      `  private readonly items: Array<T> = []; static count: number = 0; declare tag: string;`,
      `  constructor(public id: number, protected label: string = "box${i}") { Box${i}.count++; }`,
      `  add(this: Box${i}<T>, item: T): this { this.items.push(item as T); return this; }`,
      `  get size(): number { return this.items.length satisfies number; }`,
      `}`,
      `export function make${i}<T>(x: T, k: Kind${i} = Kind${i}.A): Box${i}<T> { return new Box${i}<T>(k as number).add(x)!; }`);
    jsx.push(`export function View${i}({ items, title }) { return (<section className="v${i}" data-n={${i}}><h1>{title}</h1>` +
      `<ul>{items.map(x => <li key={x}>{x}</li>)}</ul><>{title && <span>{title}</span>}</></section>); }`);
  }
  ts.push(`console.log(make0(1).size + make399("x").size);`); jsx.push(`console.log(typeof View0);`);
  const at = { ts: join(tmp, "large.ts"), jsx: join(tmp, "large.jsx") };
  std.writeFile(at.ts, ts.join("\n") + "\n"); std.writeFile(at.jsx, jsx.join("\n") + "\n");
  return at;
}
let large;

// One group on one build: a list of { name, value, unit, better }, or an error.
function measure(g, b) {
  const proc = (args, cwd) => { const r = run(args, cwd); if (r.status !== 0) throw new Error(`${args.join(" ")} exited with ${r.status}\n${r.err.slice(0, 600)}`); return r; };
  switch (g.kind) {
    case "child": {
      const child = b.plainModules ? join(plainCopies(), "child.js") : join(here, "child.js");
      const r = proc([b.exe, child, g.id, String(opts.time), here]);
      return marked(r.err);
    }
    case "micro": {
      // in the scratch folder, so that it finds no microbench.txt to compare with
      const file = b.plainModules ? join(plainCopies(), "microbench.js") : join(root, "suites", "engine", "tests", "microbench.js");
      const r = proc([b.exe, file], tmp), out = [];
      for (const l of r.out.split("\n")) {
        const m = /^\s*(\w+)\s+(\d+)\s+([\d.]+)\s*$/.exec(l);
        if (m && m[1] !== "total") out.push({ name: "micro: " + m[1], value: +m[3], unit: "ns", better: "lower" });
      }
      if (!out.length) throw new Error("microbench.js printed no results");
      return out;
    }
    case "startup": {
      const n = 20; let ms = 0;
      for (let i = 0; i < n; i++) ms += proc([b.exe, "-q"]).ms;
      let withConsole = 0;
      for (let i = 0; i < n; i++) withConsole += proc([b.exe, "-e", "console.log(1)"]).ms;
      return [{ name: "startup: start and quit", value: ms / n, unit: "ms", better: "lower" },
        { name: "startup: start, console.log, quit", value: withConsole / n, unit: "ms", better: "lower" }];
    }
    case "transpile": {
      large ??= sources();
      const base = proc([b.exe, "-q"]).ms, out = [];
      for (const [k, f] of Object.entries(large)) {
        let best = Infinity;
        for (let i = 0; i < 3; i++) best = Math.min(best, proc([b.exe, f]).ms);
        out.push({ name: `transpile: ${k === "ts" ? "TypeScript, 4000 lines" : "JSX, 400 components"}`, value: Math.max(0, best - base), unit: "ms", better: "lower" });
      }
      return out;
    }
    case "embed": {
      if (!b.embed) return null;
      return marked(proc([b.embed, String(opts.time)]).out);
    }
  }
}

// the rounds
const results = builds.map(() => new Map());   // name -> { unit, better, values: [] }
let failed = 0;
const started = Date.now();
for (let round = 1; round <= opts.rounds; round++) {
  std.err.puts(`round ${round} of ${opts.rounds}\n`);
  for (const g of groups) {
    const order = builds.map((b, i) => i);
    if (round % 2 === 0) order.reverse();
    for (const i of order) {
      let list;
      if (builds[i].other && !OTHER_GROUPS.includes(g.id)) continue;
      try { list = measure(g, builds[i]); } catch (e) {
        // another engine that lacks what a group uses has no column there; not a failure
        if (builds[i].other) { if (round === 1) std.err.puts(`${g.id} on ${builds[i].label}: ${e.message.split("\n")[0]}\n`); continue; }
        failed++; std.err.puts(`${g.id} on ${builds[i].label}: ${e.message}\n`); continue;
      }
      if (list === null) continue;
      for (const r of list) {
        const m = results[i].get(r.name) ?? { unit: r.unit, better: r.better, values: [] };
        m.values.push(r.value); results[i].set(r.name, m);
      }
    }
  }
}

// the summary
const median = v => { const s = [...v].sort((a, b) => a - b), h = s.length >> 1; return s.length % 2 ? s[h] : (s[h - 1] + s[h]) / 2; };
const stats = m => { const md = median(m.values); return { median: md, min: Math.min(...m.values), max: Math.max(...m.values), spread: md ? (Math.max(...m.values) - Math.min(...m.values)) / md * 100 : 0, unit: m.unit, better: m.better, values: m.values }; };
const fmt = v => v >= 1000 ? v.toFixed(0) : v >= 100 ? v.toFixed(1) : v >= 10 ? v.toFixed(2) : v.toFixed(3);
// positive when `now` is better than `then`
const change = (now, then, better) => better === "higher" ? (now / then - 1) * 100 : (then / now - 1) * 100;
const sign = p => (p >= 0 ? "+" : "") + p.toFixed(1) + "%";

const mine = new Map([...results[0]].map(([k, m]) => [k, stats(m)]));
const of = i => new Map([...results[i]].map(([k, m]) => [k, stats(m)]));
const other = builds[1] && !builds[1].other ? of(1) : null;
// the other engines: the change is positive when this build is faster than that engine
const engines = builds.map((b, i) => b.other ? { label: b.label, map: of(i) } : null).filter(Boolean);
const head = ["benchmark", "median", "unit", "spread"];
if (other) head.push("base", "change");
for (const e of engines) head.push(e.label, "change");
if (saved) head.push("saved", "change");
const rows = [];
for (const [name, s] of mine) {
  const row = [name, fmt(s.median), s.unit, s.spread.toFixed(1) + "%"];
  if (other) { const o = other.get(name); row.push(o ? fmt(o.median) : "-", o ? sign(change(s.median, o.median, s.better)) : "-"); }
  for (const e of engines) { const o = e.map.get(name); row.push(o ? fmt(o.median) : "-", o ? sign(change(s.median, o.median, s.better)) : "-"); }
  if (saved) { const o = saved.results?.[name]; row.push(o ? fmt(o.median) : "-", o ? sign(change(s.median, o.median, s.better)) : "-"); }
  rows.push(row);
}
const width = head.map((h, i) => Math.max(h.length, ...rows.map(r => r[i].length)));
const line = r => r.map((c, i) => i === 0 ? c.padEnd(width[i]) : c.padStart(width[i])).join("  ");
print(line(head)); print(width.map(w => "-".repeat(w)).join("  "));
for (const r of rows) print(line(r));
// The geometric mean of the changes: one number for the whole run.
const geo = get => { const c = []; for (const [name, s] of mine) { const o = get(name); if (o && o.median > 0 && s.median > 0) c.push(1 + change(s.median, o.median, s.better) / 100); } return c.length ? sign((Math.exp(c.reduce((a, x) => a + Math.log(x), 0) / c.length) - 1) * 100) : "-"; };
print("");
if (other) print(`against base: ${geo(n => other.get(n))} (geometric mean of the changes)`);
for (const e of engines) print(`against ${e.label}: ${geo(n => e.map.get(n))} (geometric mean of the changes, in ${e.map.size} benchmarks)`);
if (saved) print(`against ${opts.compare}: ${geo(n => saved.results?.[n])} (geometric mean of the changes)`);
print(`${mine.size} benchmarks, ${opts.rounds} rounds, ${((Date.now() - started) / 1000).toFixed(0)}s${failed ? `, ${failed} failed` : ""}`);

if (opts.save) {
  const obj = { exe, date: new Date().toISOString(), platform: os.platform, rounds: opts.rounds, time: opts.time, results: Object.fromEntries(mine) };
  std.writeFile(opts.save, JSON.stringify(obj, null, 1) + "\n");
  print(`saved: ${opts.save}`);
}
std.exit(failed ? 1 : 0);
