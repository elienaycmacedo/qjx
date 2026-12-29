// The V8 benchmark suite, version 7 (v8/, as published with its own README and licenses).
// Each benchmark gives a score: higher is better. The files are classic scripts that share the
// global object, so they are evaluated in it, in the order of the suite's run.js.
import * as std from "qjs:std";
const dir = import.meta.dirname.replace(/[\\/]cases$/, "") + "/v8/";
for (const f of ["base", "richards", "deltablue", "crypto", "raytrace", "earley-boyer", "regexp", "splay", "navier-stokes"])
  std.evalScript(std.loadFile(dir + f + ".js"), { filename: f + ".js" });
let failed = false;
BenchmarkSuite.RunSuites({
  NotifyResult: (name, result) => report("v8: " + name, +result),
  NotifyError: (name, error) => { failed = true; std.err.puts(`v8: ${name}: ${error}\n`); },
  NotifyScore: score => report("v8: score", +score),
});
if (failed) std.exit(1);
