// Tests of Wirch's executable, run by wirch itself:
// output/bin/wirch suites/cli/run.js [wirch] [folder of the executables].
// The expected output of the files in bun-files.js is Bun 1.5.0's, kept in bun/ and written again by bun-refs.js.
import * as std from "qjs:std";
import * as os from "qjs:os";
import { BUN } from "./bun-files.js";
const WIN = os.platform === "win32", sep = WIN ? "\\" : "/", EXE = WIN ? ".exe" : "";
const join = (...parts) => parts.join(sep), exists = p => os.stat(p)[1] === 0, sleep = ms => new Promise(r => setTimeout(r, ms));
const mkdirSync = p => { let at = null; for (const s of p.split(/[\\/]/)) { at = at === null ? s || sep : at.endsWith(sep) ? at + s : at + sep + s; if (s && !exists(at)) os.mkdir(at); } };
const rmSync = p => { if (os.remove(p) < 0 && exists(p)) throw Error("could not remove " + p); };
const here = import.meta.dirname, BIN = os.realpath(scriptArgs[2] ?? join(here, "..", "..", "output", "bin"))[0], tmp = join(here, ".tmp"); mkdirSync(tmp);
const only = scriptArgs[1]; let failed = 0, n = 0, files = 0; const queue = [];
// At most 3 processes at a time, in order of arrival.
let active = 0; const waiting = [];
async function slot(fn) { if (active >= 3) await new Promise(r => waiting.push(r)); active++; try { return await fn(); } finally { active--; waiting.shift()?.(); } }
// Every case runs with WIRCH_FREE_AT_EXIT, so wirch frees the whole runtime at exit, as an embedder does, and a bad free shows here.
const ENV = { ...std.getenviron(), WIRCH_FREE_AT_EXIT: "1" };
// Runs a program with its output in files, which are read once it ends; ends it after 20 seconds.
async function run(exe, args, input, cwd = here) {
  const k = files++, name = s => join(tmp, `run-${k}.${s}`), fds = [];
  try {
    std.writeFile(name("in"), input ?? "");
    for (const s of ["in", "out", "err"]) fds.push(os.open(name(s), s === "in" ? os.O_RDONLY : os.O_WRONLY | os.O_CREAT | os.O_TRUNC));
    const pid = os.exec([exe, ...args], { block: false, cwd, env: ENV, stdin: fds[0], stdout: fds[1], stderr: fds[2] });
    for (const fd of fds.splice(0)) os.close(fd);
    let c = null;
    for (let t = Date.now(); c === null; await sleep(5)) {
      const [ret, status] = os.waitpid(pid, os.WNOHANG);
      if (ret === pid) c = status & 0x7f ? -(status & 0x7f) : (status >> 8) & 0xff;
      else if (Date.now() - t > 20000) { os.kill(pid, os.SIGTERM ?? 15); t = Infinity; }
    }
    const text = s => (std.loadFile(name(s)) ?? "").replaceAll("\r\n", "\n");
    return { o: text("out"), e: text("err"), c };
  } finally {
    for (const fd of fds) os.close(fd);
    for (const s of ["in", "out", "err"]) os.remove(name(s));
  }
}
const addCase = (name, exe, args, expected, { code = 0, error, input } = {}) => queue.push(slot(async () => {
  const r = await run(exe, args, input); n++;
  if ([].concat(expected).includes(r.o) && r.c === code && (error ? error.test(r.e) : !r.e)) return;
  failed++; console.log(`FAILED ${name}\n  code ${r.c}\n  output ${JSON.stringify(r.o)}\n  expected ${JSON.stringify(expected)}\n  error ${r.e.slice(0, 400)}`);
}));
const fromBun = {}; for (const f of BUN) fromBun[f] = std.loadFile(join(here, "bun", f + ".txt"));
const CLONE = `DataCloneError DataCloneError DataCloneError DataCloneError DataCloneError RangeError\n` + [["base", "Error", "e"], ["type", "TypeError", "t"], ["agg", "Error", "a"], ["sub", "Error", "s"], ["nomsg", "Error"], ["empty", "RangeError"], ["objmsg", "Error", "conv"], ["getmsg", "Error"], ["nullproto", "Error", "p"], ["nm", "SyntaxError", "nm"]].map(([k, t, m]) => { const s = `${t} ${t} ${m ?? ""} ${m === undefined ? "stack" : "message,stack"} string true undefined undefined`; return `${k} ${s} | ${s}\n`; }).join("") + "same true true\n";
const CONSUME2 = "MapIterator { \n  [ 1, 2 ],\n} MapIterator { \n  [ 1, 2 ],\n}\n[\n  SetIterator { \n    \"a\",\n  }, SetIterator { \n    \"a\",\n  }\n]\n{\n  s: SetIterator { \n    \"a\",\n  },\n} SetIterator { \n  \"a\",\n}\nMapIterator { \n  [ 1, 2 ],\n} MapIterator { \n  [ 1, 2 ],\n}\n┌───┬────────┐\n│   │ Values │\n├───┼────────┤\n│ 0 │ a      │\n└───┴────────┘\n┌───┬────────┐\n│   │ Values │\n├───┼────────┤\n│ 0 │ a      │\n└───┴────────┘\n[\n  [ 1, 2 ]\n] [ \"a\" ] MapIterator { } SetIterator { }\n";
const TS = "3 4 Blue 5 z naïve 2 olé 4\n9 true true\n9\n", JSX = '"x" k 3 1 true\n';
for (const v of ["wirch"]) {
  if (only && only !== v) continue;
  const q = join(BIN, v + EXE), c = (name, args, expected, o) => addCase(`${v} ${name}`, q, args, expected, o);
  c("ts", ["ts.ts"], TS); c("ts with a backslash", [join(here, "ts.ts")], TS); c("tsx", ["jsx.tsx"], JSX); c("classic jsx", ["classic.jsx"], "<a href><b>hi</b></a>\n");
  const d = join(tmp, v + " ç"); mkdirSync(d, { recursive: true });
  c("std", ["std.js", d.replaceAll("\\", "/")], `line 1 line 2 null\n${WIN ? "16 16" : "14 14"} true\n0 null\n00042 x 1.50 undefined string\n{"a":[1,"é",null]}\nundefined undefined undefined function object Wirch\npopen\ns m t1 t2\n`);
  c("limit in a worker", ["--memory-limit", "32000", "limit.js"], "InternalError out of memory\n");
  c("long path", ["long.js", join(tmp, v + "-long").replaceAll("\\", "/"), q], `true 7 7 ${WIN ? 21 : 20} 0 m.js,s.js\n0 0 0 2\n`.repeat(WIN ? 2 : 1) + "0000000\n");
  c("long string", ["-e", "try { 'x'.repeat(2 ** 30) } catch (e) { print(e.name, e.message) }"], "RangeError Out of memory\n");
  c("null byte in a path", ["null-byte.mjs"], ".".repeat(27) + "\nReferenceError\nReferenceError\nReferenceError\n" + JSON.stringify(["[a\0b]", "[   a\0b]", "[a\0b   ]", "[a\0b   ]", "[a\0]", "[   a\0]"]) + "\n"); c("no extension", ["noext"], "ok 42 1\n"); c("unknown extension", ["type.foo"], "ok 42 1\n");
  c("import with a duplicate name", ["duplicate-name.mjs"], "", { code: 1, error: /SyntaxError: "x" has already been declared/ });
  c("corrupt bjson", ["-m", "bjson-corrupt.js"], "true true\nTypeError\nTypeError\n");
  c("regular expression error", ["-e", "try { eval('1;\\n /[z-a]/') } catch (e) { print(e.name, /<input>:2:2/.test(e.stack)) }"], "SyntaxError true\n");
  c("worker in ts", ["worker.js"], "double 42\n"); c("waitAsync", ["wait.js"], "timed-out true\nok\ntimed-out\n");
  c("language", ["language.js"], `object 2025-02-28 2024-01-01T05:30:00+05:30[+05:30]\nobjectundefined false true\ntail\nRangeError\n`);
  c("intl", ["intl.js"], "R$ 1.234,50 janeiro\n-04:00 M05L aäz\n");
  c("time zone", ["timezone.mjs"], "Asia/Tokyo 21 -540 Asia/Tokyo Asia/Tokyo\nBogus/Zone 21 -540 Asia/Tokyo Asia/Tokyo\namerica/new_york 21 -540 Asia/Tokyo Asia/Tokyo\nGMT+3 12 0 UTC UTC\nEurope/Paris 14 -60 Europe/Paris Europe/Paris\n");
  c("tla that never settles", ["tla.mjs"], "before\n", { code: 1, error: /never settled/ }); c("error", ["error.js"], "", { code: 1, error: /TypeError.*\n.*error\.js:1/ }); c("syntax", ["syntax.ts"], "", { code: 1, error: /SyntaxError.*\n.*syntax\.ts:1/ }); c("module that throws", ["throws.mjs"], "", { code: 1, error: /RangeError: end\n.*throws\.mjs:2/ });
  c("-e", ["-e", "print(6*7, 'é')"], "42 é\n"); c("-e --ts", ["--ts", "-e", "let a: number = 1; print(a)"], "1\n"); c("-e module", ["-e", "import * as o from 'qjs:os'; print(typeof o.now)"], "function\n"); c("stdin", ["-"], "oi\n", { input: "print('oi')" });
  c("--std", ["--std", "-e", "print(typeof std.open, typeof os.open, typeof bjson.read)"], "function function function\n"); c("-v", ["-v"], "0.19.0\n"); c("-I", ["-I", "lib/sum2.js", "-e", "print(inc)"], "7\n");
  c("memory limit", ["--memory-limit", "4M", "-e", "let a=[]; for(;;) a.push('x'.repeat(1e5)+a.length+Math.random())"], "", { code: 1, error: /^InternalError: out of memory/ });
  c("out of memory can be caught", ["--memory-limit", "2M", "memory.js"], "true InternalError out of memory\n0 InternalError: out of memory\n1 InternalError: out of memory\n2 InternalError: out of memory\np InternalError: out of memory\n");
  c("-c with a template that is not an executable", ["-c", "args.js", "--exe", "args.js", "-o", join(tmp, v + "-modelo.exe")], "", { code: 1, error: /is not an executable/ });
  c("goes on after a top-level error", ["resume1.js"], "s\nt1\nq\n", { code: 1, error: /^Error: top\n/ });
  // t0 is due in the same millisecond as a, or in the next one: Bun prints t0 before or after n1 by that.
  c("goes on after an error in a timer", ["resume2.js"], ["a\nt0\nn1\n", "a\nn1\nt0\n"], { code: 1, error: /^Error: x\n/ });
  c("repl", ["-i"], '3\n3\n{ a: 1, b: [ 1, "é", undefined ] }\n5\n42\nUncaught ReferenceError: missing is not defined\n    at <anonymous> (<evalScript>:1:1)\n14\nMap(1) { "k" => { z: null } }\n"a\\nb"\n', { input: '1+2\n_\n{a:1, b:[1,"é",undefined]}\nconst k = 5; k\nawait Promise.resolve(42)\nmissing\nfunction f(x) {\n  return x * 2 // }\n}\nf(7)\nnew Map([["k",{z:null}]])\n`a\nb`\n' });
  c("repl blank line", ["-i"], "1\n3\n", { input: "function h() {\n\n  return 1\n}\nh()\n\n1+2\n" });
  c("repl .load", ["-i"], '7\n{ type: "b", key: null, props: { a: "1", children: "t" } }\nSyntaxError\n', { input: ".load load.ts\n.load load.tsx\ntry { std.evalScript('let q: number = 1') } catch (e) { print(e.name) }\n" });
  c("orphan worker", ["orphan.js"], "end 0\nend 1\nend 2\nlate only later\necho echo one\necho echo two\nDataCloneError DataCloneError TypeError DataCloneError 8\n0 0 true DataCloneError\n0 undefined\nback 7\n");
  c("type arguments in jsx", ["types.tsx"], '[{},{"items":[1]},{"children":"t"},{"x":"1","children":2},{},{},{"y":"2"},{"z":true,"children":"s"},{"v":7}]\n12\n');
  c("errors in a worker", ["failures.js"], "continues\nhandled\nafter top\nbefore stop\nend\n", { error: /^Error: in timer\n.*\nPossibly unhandled promise rejection: Error: promise\n.*\nPossibly unhandled promise rejection: Error: async\n.*\nError: at top\n.*\nTypeError: top-level await: the promise was never settled\n\s*$/ });
  for (const x of ["(a: number): number\n=> a", "async (a: number): Promise<number> // c\n=> a", "<T,>(a: T)\n: T /*\n*/ => a", "1 ? (a: number): number\n=> a : 2"]) c("line break before => " + x, ["--ts", "-e", "const f = " + x], "", { code: 1, error: /unexpected newline before '=>'/ });
  c("stack of a static block", ["-e", "try { class C { static { throw new Error('a') } } } catch (e) { print(e.stack.split('\\n').length, /:0:/.test(e.stack)) }"], "3 false\n");
  c("std.writeFile with a slice", ["slice.js", join(tmp, v + "-fatia.bin")], "9,8,7,6\n8,7\n8,7\n3,2\n9,8,7,6\n\n\n195,169\n9,8,7,6\nRangeError\n");
  c("error with a cause", ["cause.js"], "false false\n", { code: 1, error: /^RangeError: end\n    at f \(cause\.js:1:\d+\)\n    at cause\.js:3:1\nCaused by: Error: cause\n    at f \(cause\.js:1:\d+\)\n    at cause\.js:3:1\n$/ });
  c("cause that is not an error", ["-e", "for (const c of ['txt', 1, null, {a: 1}, [1]]) { const e = new Error('m', { cause: c }); e.stack = ''; console.log(e) }"], "error: m\n".repeat(5));
  c("--test262 follows the proposal", ["--test262", "proposal.js"], "true false undefined\n");
  for (const f of BUN) c(f + " as in Bun", [f], fromBun[f]);
  c("jsx in .js", ["jsx-in-js.js"], "div true 2\n"); c("Error in a worker", ["clone.js"], CLONE);
  c("std.exit in a worker", ["exit.js"], "before 0\nbefore 1\nasync\nbefore 2\nbefore 3\ntop\nwaiting\nmain alive\n");
  for (const x of ["&#x110000;", "&#1114112;", "&#-5;", "&#99999999999;"]) for (const s of [`<a>${x}</a>`, `<a b="${x}"/>`]) c("entity " + s, ["--jsx", "-e", s], "", { code: 1, error: RegExp("^SyntaxError: JSX entity escape is too big: " + x.slice(1, -1).replace("#", "\\#") + "\n") });
  c("field order", ["fields.ts"], '[{"q":7,"p":2,"x":2},{"a":5,"tag":"B","b":5,"c":3,"x":7,"y":2},{"a":3,"tag":"B","w":3,"z":1},{"a":1,"c":1,"k":5}]\n4 v,n\n');
  c("enum with brackets and abstract", ["names.ts"], '{"2":"c","3":"d","4":"e f","10":"g","c":2,"d":3,"e f":4,"g":10} x\nfunction\nReferenceError: abstract is not defined\n');
  c("return type on the next line", ["return-type.ts"], "1 x 2 5 s3\ncase\n"); c("json names", ["names.mjs"], "a,b,café au lait,default a,b,café au lait,default 1 3 2 5 a,default default\n"); c("json names with -m", ["-m", "names.mjs"], "a,b,café au lait,default a,b,café au lait,default 1 3 2 5 a,default default\n"); c("json with a BOM", ["bom.mjs"], '{"a":[1,"é"]} true 2\n');
  c("descriptors", ["desc.js"], `0 ${Array(3).fill("true,true,true,true,,false,TypeError,TypeError").join(" ")}\noutput\nfile 6 0\npipe one\ntimer\npipe two\nend 0\n`);
  c("showing does not consume the iterator", ["consume2.js"], CONSUME2);
  c("key with spread", ["key.jsx"], '{"type":"b","key":"s","props":{"a":1}}\n{"type":"b","key":"k","props":{"a":1}}\n{"type":"b","key":"1","props":{"a":1,"children":"x"}}\n{"type":"b","key":"k","props":{"a":1,"children":[{"type":"i","key":null,"props":{}},{"type":"u","key":null,"props":{}}]}}\n{"type":"b","key":"s","props":{"a":1}}\n{"type":"b","key":"z","props":{"a":1}}\n{"key":"s","a":1}\n{"type":"b","key":null,"props":{}}\n[{"type":"b","key":null,"props":{"x":true,"a":"1"}}]\ntrue {"a":1}\n');
  c("JSX inside parentheses and brackets", ["nested.tsx"], '[["b","a"],["F",0],["F",["]",["oj",0],"2}"]]] {"a":["b",[["u","{"],1]]}\n["i",["b","it\'s ("]] [["b","/"]] {"y":2} [["b",")"],["a:b",0]] true,true\n["b","\'"] 2\n');
  c("jsxImportSource", ["source.jsx"], '[{"my":"b","props":{"x":"1","children":"t"},"key":"k"},{"my":"F","props":{"children":[{"my":"i","props":{}},{"my":"u","props":{}}]}}]\n');
  c("jsxImportSource that does not exist", ["missing-source.jsx"], "", { code: 1, error: /missing-runtime/ });
  c("lines in JSX", ["line.jsx"], "8\n14\n15\n1 17\n17\n18\n"); c("error line in JSX", ["syntax-line.jsx"], "", { code: 1, error: /SyntaxError.*\n.*syntax-line\.jsx:5:3/ });
  const EL = '{"type":"b","key":null,"props":{"x":"1"}}\n', src = 'console.log(JSON.stringify(<b x="1" />))';
  c("-e --jsx", ["--jsx", "-e", src], EL); c("stdin --jsx", ["--jsx", "-"], EL, { input: src });
  c("repl --jsx", ["--jsx", "-i"], '{ type: "b", key: "k", props: { a: 1, children: "t" } }\n3\n', { input: 'const p = {a:1}; <b {...p}\n  key="k">t</b>\n1+2\n' });
  c("-c with two types", ["-c", "ts.ts", "-o", join(tmp, v + "-no.exe")], "", { code: 1, error: /two different types/ });
  c("repl --ts", ["--ts", "-i"], "8\n", { input: "let n: number = 8\nn as number\n" });
  c(".cts with import and export", ["esm.cts"], "42\n"); c(".cts without them", ["script.cts"], "3 object\n");
  c("CommonJS imported by an ES module, and require() of both", [join("cjs", "main.mjs")], "b.cjs object true\na.mjs\nmain 1 default,k,later 1 D 1\n1 2 2 true\n");
  c("a CommonJS main file", [join("cjs", "main.cjs")], "b.cjs object true\n1 1 object true true\nMODULE_NOT_FOUND true\n");
  c("paths and baseUrl of tsconfig.json", [join("paths", "src", "app", "main.ts")], "lib/a vendor lib/a base\n");
  c("unhandled rejection at the last turn", ["-e", "(async () => { throw new TypeError('late') })(); console.log('end')"], "end\n", { code: 1, error: /^TypeError: late\n/ });
  c("legacy decorators, metadata and assigned fields from tsconfig.json", [join("legacy", "decorators.ts")],
    "run design:returntype Boolean\nrun design:paramtypes String,Number\nrun design:type Function\narg run 0\nmethod run desc\n" +
    "value design:type Object\nfield value none\nmake design:returntype C\nmake design:paramtypes \nmake design:type Function\n" +
    "static make desc\nclass design:paramtypes Service,Number\nctor undefined 0\nclass C none\nsetter 1\ntrue \n");
  c("declaration file", ["decl.d.ts"], ""); c("types from a declaration file", ["decl-use.ts"], "leaf null\n");
  c("std.evalScript with a file name", ["-e", "import * as std from 'qjs:std'; print(std.evalScript('let a: number = 6; a * 7', { filename: 'a.ts' })); print(typeof std.evalScript('export const x: number;', { filename: 'a.d.ts', compile_only: true, compile_module: true })); try { std.evalScript('let a: number', { filename: 'a.js' }) } catch (e) { print(e.name, /a\\.js:1:6/.test(e.stack)) }"], "42\nunknown\nSyntaxError true\n");
  queue.push((async () => {   // -c
    for (const [file, expected] of [["bundle.ts", TS], ["jsx.tsx", JSX], ["args.js", `2 ${v}-args.js.exe one\n`], ["source.jsx", 0]]) {
      const out = join(tmp, `${v}-${file}.exe`); addCase(`${v} -c ${file}`, q, ["-c", file, "-o", out], ""); await queue.at(-1);
      if (!exists(out)) continue;
      const r = await slot(async () => { const r = await run(out, ["one"], undefined, tmp); return [r.o, r.e]; }); n++;
      if (r[0].replaceAll("\r\n", "\n") !== expected && expected || r[1] || !r[0]) { failed++; console.log(`FAILED ${v} program from -c ${file}`, r); } for (let k = 0; ; k++) try { rmSync(out); break; } catch (e) { if (k > 20) throw e; await sleep(200); }
    }
  })());
}
for (let i = 0; i < queue.length; i++) await queue[i];
console.log(`${n - failed} of ${n} pass`); std.exit(failed ? 1 : 0);
