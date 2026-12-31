// One benchmark process, started by run.js: output/bin/wirch suites/bench/child.js CASE MS [DIR]
// CASE names a file of cases/ (without .js) that calls bench(name, fn) for each of its benchmarks. Each fn runs
// first for a warm-up, then in batches that grow until MS milliseconds of CPU time have passed (of
// time on Windows); the result is the time of one call. A fn may return a promise, which is awaited. The results go to stderr,
// one line each, after "@bench ", as JSON: { name, value, unit, better }.
import * as std from "qjs:std";
import * as os from "qjs:os";

const [name, ms = "500", dir] = scriptArgs.slice(1), budget = +ms;
// DIR: the folder of suites/bench/, which a copy of this file run by another engine (run.js
// --others) is not in; the cases read their data from there
globalThis.benchDir = dir ?? scriptArgs[0].replace(/[^\\/]*$/, "");
const list = [];
globalThis.bench = (label, fn, { unit = "ns" } = {}) => { list.push({ name: label, fn, unit }); };
// For cases whose result is a score of their own, as the V8 suite: higher is better.
globalThis.report = (name, value, unit = "score", better = "higher") => {
  std.err.puts(`@bench ${JSON.stringify({ name, value, unit, better })}\n`); std.err.flush();
};
// CPU time where the system gives it (not on Windows), so that other programs weigh less on the result
const clock = os.cputime ?? os.now, now = () => clock() / 1000;   // milliseconds, as a float

async function measure(fn) {
  let sink, n = 1, calls = 0, spent = 0;
  const run = async count => {
    const t = now();
    for (let i = 0; i < count; i++) { const r = fn(); sink = r && typeof r.then === "function" ? await r : r; }
    return now() - t;
  };
  // warm-up: a fifth of the budget
  for (let t = 0; t < budget / 5; n *= 2) t += await run(n);
  n = 1;
  while (spent < budget) { spent += await run(n); calls += n; if (spent < budget / 10) n *= 2; }
  globalThis.__benchSink = sink;
  return spent / calls;
}

await import(`./cases/${name}.js`);
for (const b of list) {
  const msPerCall = await measure(b.fn), unit = b.unit;
  report(b.name, unit === "us" ? msPerCall * 1e3 : msPerCall * 1e6, unit, "lower");
}
