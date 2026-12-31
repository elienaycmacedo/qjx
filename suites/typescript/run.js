// Wirch against the TypeScript test suite (tests/cases/compiler and tests/cases/conformance of
// microsoft/TypeScript), run by wirch itself:
//
//   output/bin/wirch suites/typescript/run.js [options] [testdata]
//
// testdata is the tsc/testdata folder of a TypeScript checkout, output/tmp/typescript/tsc/testdata
// by default (the Tests section of README.md says how to fetch it). Most of the suite tests the
// type checker, and Wirch erases types without checking them, so it is measured on what it does:
//
//   parse  Every file that tsc reads without a syntax error compiles in wirch, which reads it as it
//          would read it from disk: by its extension, and TypeScript and JSX files as modules, as
//          Bun does. A file counts when tsc reads it (it is in the .types baseline, when there is
//          one) and, in at least one of its configurations, the error baseline gives it no error
//          that makes the source invalid: a TS1xxx error or one of INVALID, such as a duplicate
//          declaration or a type in a .js file. Not counted either: a file whose JavaScript from
//          tsc does not compile in wirch (not valid JavaScript once its types are gone), and one that
//          only compiles as a script, which is how tsc reads a file without import or export.
//   run    In the cases whose files all pass parse, the main file, run by wirch, behaves as the
//          JavaScript that tsc wrote for it, also run by wirch: the same output, exit code and kind
//          of error. The main file is the last one of the case that has JavaScript in
//          the baseline, from the configuration with the newest target, ES modules before
//          CommonJS. Not counted: cases whose JavaScript does not run in wirch (CommonJS, which wirch
//          does not load, a module that is not in the case, tsc's helpers, the JSX factory).
//
// Options: -f text   only the cases whose path has text
//          -j n      n processes at a time (4)
//          -p        parse only
//          -v        print each failure
//          -o file   write the failures to file, one per line
//          -u        write the failures to typescript_errors.txt
//
// The failures in typescript_errors.txt are known: the summary names the ones that are new and the
// known ones that now pass, and the exit code is 1 if there is any.
import * as std from "qjs:std";
import * as os from "qjs:os";

const WIN = os.platform === "win32", sep = WIN ? "\\" : "/", EXE = WIN ? ".exe" : "";
const join = (...parts) => parts.join(sep), exists = p => os.stat(p)[1] === 0, sleep = ms => new Promise(r => setTimeout(r, ms));
const isDir = p => { const [st, err] = os.stat(p); return !err && (st.mode & os.S_IFMT) === os.S_IFDIR; };
const mkdirs = p => { let at = null; for (const s of p.split(/[\\/]/)) { at = at === null ? s || sep : at.endsWith(sep) ? at + s : at + sep + s; if (s && !exists(at)) os.mkdir(at); } };
const write = (file, text) => { mkdirs(file.slice(0, file.lastIndexOf(sep))); std.writeFile(file, text); };
// Text files in UTF-16, with a byte order mark: a few cases are, and tsc reads them.
const utf16 = bytes => bytes.length >= 2 && (bytes[0] === 0xff && bytes[1] === 0xfe ? "le" : bytes[0] === 0xfe && bytes[1] === 0xff ? "be" : null);
function loadText(path) {
  const bytes = std.loadFile(path, { binary: true }), order = bytes && utf16(bytes);
  if (!order) return { text: std.loadFile(path), order: null };
  let text = "";
  for (let i = 2; i + 1 < bytes.length; i += 2) text += String.fromCharCode(order === "le" ? bytes[i] | bytes[i + 1] << 8 : bytes[i] << 8 | bytes[i + 1]);
  return { text, order };
}
function writeUtf16(file, text, order) {
  const bytes = new Uint8Array(2 + 2 * text.length);
  bytes.set(order === "le" ? [0xff, 0xfe] : [0xfe, 0xff]);
  for (let i = 0; i < text.length; i++) { const c = text.charCodeAt(i); bytes[2 + 2 * i] = order === "le" ? c & 0xff : c >> 8; bytes[3 + 2 * i] = order === "le" ? c >> 8 : c & 0xff; }
  mkdirs(file.slice(0, file.lastIndexOf(sep)));
  const f = std.open(file, "wb"); f.write(bytes.buffer, 0, bytes.length); f.close();
}
function removeTree(p) {
  if (isDir(p)) for (const n of os.readdir(p)[0]) if (n !== "." && n !== "..") removeTree(join(p, n));
  os.remove(p);
}

// --- options ---
const here = import.meta.dirname, root = join(here, "..", "..");
let filter = "", jobs = 4, verbose = false, parseOnly = false, outFile = null, update = false, data = join(root, "output", "tmp", "typescript", "tsc", "testdata");
for (let i = 1; i < scriptArgs.length; i++) {
  const a = scriptArgs[i];
  if (a === "-f") filter = scriptArgs[++i];
  else if (a === "-j") jobs = +scriptArgs[++i];
  else if (a === "-v") verbose = true;
  else if (a === "-p") parseOnly = true;
  else if (a === "-o") outFile = scriptArgs[++i];
  else if (a === "-u") update = true;
  else data = a;
}
const WIRCH = os.realpath(join(root, "output", "bin", "wirch" + EXE))[0], CHECK = join(here, "check.js"), tmp = join(here, ".tmp");
if (!isDir(join(data, "tests", "cases"))) { console.log(`no TypeScript tests in ${data}: see the Tests section of README.md`); std.exit(2); }

// --- processes: at most `jobs` at a time, with the output in files ---
// Some TypeScript cases iterate forever on purpose and allocate until the timeout stops them,
// reaching several GB each; with `jobs` of them at once the machine runs out of memory. Each
// process is capped at MEMORY_LIMIT KB, so it stops with an out-of-memory error instead.
const MEMORY_LIMIT = 1024 * 1024;
let active = 0, runs = 0; const waiting = [];
async function slot(fn) { if (active >= jobs) await new Promise(r => waiting.push(r)); active++; try { return await fn(); } finally { active--; waiting.shift()?.(); } }
async function run(args, timeout, cwd = here) {
  const k = runs++, name = s => join(tmp, `run-${k}.${s}`), fds = [];
  try {
    fds.push(os.open(WIN ? "NUL" : "/dev/null", os.O_RDONLY));
    for (const s of ["out", "err"]) fds.push(os.open(name(s), os.O_WRONLY | os.O_CREAT | os.O_TRUNC));
    const pid = os.exec([WIRCH, "--memory-limit", String(MEMORY_LIMIT), ...args], { block: false, cwd, stdin: fds[0], stdout: fds[1], stderr: fds[2] });
    for (const fd of fds.splice(0)) os.close(fd);
    let code = null, timedOut = false;
    for (let t = Date.now(); code === null; await sleep(2)) {
      const [ret, status] = os.waitpid(pid, os.WNOHANG);
      if (ret === pid) code = status & 0x7f ? -(status & 0x7f) : (status >> 8) & 0xff;
      else if (Date.now() - t > timeout) { os.kill(pid, os.SIGKILL ?? 9); t = Infinity; timedOut = true; }
    }
    const text = s => (std.loadFile(name(s)) ?? "").replaceAll("\r\n", "\n");
    return { out: text("out"), err: text("err"), code, timedOut };
  } finally {
    for (const fd of fds) os.close(fd);
    for (const s of ["out", "err"]) os.remove(name(s));
  }
}

// --- the cases, split into files as the TypeScript harness does ---
function* walk(dir) {
  for (const n of os.readdir(dir)[0].sort()) {
    if (n === "." || n === "..") continue;
    const p = join(dir, n);
    if (isDir(p)) yield* walk(p); else if (/\.(ts|tsx|js)$/.test(n)) yield p;
  }
}
const OPTION = /^\/{2}\s*@(\w+)\s*:\s*([^\r\n]*)/;
// The files of a case. "@symlink: a,b" after a file's name makes a and b links to it, which the
// case writes as copies: a link outside node_modules is read as the file it names, as tsc does.
function units(path, text) {
  const files = []; let name = null, content, links = [];
  const add = () => { files.push({ name, content: content ?? "" }); for (const l of links) files.push({ name: l, content: content ?? "", link: true }); links = []; };
  for (const line of text.replace(/^\uFEFF/, "").split(/\r?\n/)) {
    const m = OPTION.exec(line);
    if (m) {
      if (m[1].toLowerCase() === "symlink" && name !== null) { links.push(...m[2].split(",").map(s => s.trim()).filter(Boolean)); continue; }
      if (m[1].toLowerCase() !== "filename") continue;
      if (name !== null) add();
      name = m[2].trim(); content = undefined;
      continue;
    }
    content = content === undefined ? line : content + "\n" + line;
  }
  name ??= path.split(/[\\/]/).at(-1); add();
  return files;
}
const slash = name => name.replace(/\\/g, "/").replace(/^(\.\/|\/)+/, ""), base = name => name.split(/[\\/]/).at(-1);
// Where a file of a case goes under .tmp: no root, drive or "..".
const safe = name => name.replace(/\\/g, "/").split("/").filter(s => s && s !== "." && s !== ".." && !/:$/.test(s)).join(sep);
// Whether wirch compiles a file of this name: TypeScript, JSX and JavaScript.
const language = name => /\.[mc]?[jt]sx?$/i.test(name);
// How wirch reads a file that it runs, for check.js: .ts and .tsx files are scripts unless they need
// module syntax, as tsc reads them; .js, .cjs and .cts files are scripts unless they only compile as
// modules, as in Bun; .mts, .mjs and .jsx files are modules.
const mode = name => /\.d\.[cm]?ts$/i.test(name) ? "m" : /\.tsx?$/i.test(name) ? "t" : /\.c?[jt]s$/i.test(name) ? "d" : "m";

// The baselines of a folder, by the name of their case: "a.js", "a(target=es5).errors.txt", "a.types"...
const listed = new Map();
function baselines(dir, name) {
  let m = listed.get(dir);
  if (!m) {
    listed.set(dir, m = new Map());
    // sorted, so that every system makes the same choices: readdir's order is the file system's
    for (const n of os.readdir(dir)[0].sort()) {
      const b = /^(.*?)(\(.*\))?\.(js|errors\.txt|types)$/.exec(n);
      if (b) (m.get(b[1]) ?? m.set(b[1], []).get(b[1])).push(n);
    }
  }
  return m.get(name) ?? [];
}
// The errors of each configuration: configuration -> Map of file -> Set of codes
// Two formats: "a.ts(1,2): error TS1005: ..." and, with @pretty, "a.ts:1:2 - error TS1005: ..."
// in color. TS6504 says that tsc does not read a .js file without allowJs: it names no place.
const ERROR = /^(.+?)(?:\(\d+,\d+\):|:\d+:\d+ -) error TS(\d+):/, UNREAD = /^error TS6504: File '(.+?)' is a JavaScript file/;
function errorBaselines(dir, name) {
  const all = new Map();
  for (const n of baselines(dir, name)) {
    if (!n.endsWith(".errors.txt")) continue;
    const byFile = new Map();
    for (const text of std.loadFile(join(dir, n)).split("\n")) {
      const line = text.replace(/\x1b\[\d+m/g, "").replace(/\r$/, "");
      if (line.startsWith("==== ")) break;
      const m = ERROR.exec(line) ?? UNREAD.exec(line), f = m && slash(m[1]);
      if (m) (byFile.get(f) ?? byFile.set(f, new Set()).get(f)).add(m[2] ? +m[2] : 6504);
    }
    all.set(n.slice(name.length, -".errors.txt".length), byFile);
  }
  return all;
}
// The files that tsc read in any configuration, from the headers of the .types baselines; null
// when there is none.
function program(dir, name) {
  const types = baselines(dir, name).filter(n => n.endsWith(".types"));
  if (!types.length) return null;
  const read = [];
  for (const n of types) for (const m of std.loadFile(join(dir, n)).matchAll(/^=== (.+) ===$/gm)) read.push(slash(m[1]));
  return read;
}
const inProgram = (read, file) => { const f = slash(file); return !read || read.some(b => b === f || b.endsWith("/" + f) || f.endsWith("/" + b)); };
// The codes that an error baseline gives a file. Its names are relative to the case, sometimes with a root.
function codesOf(byFile, file) {
  const f = slash(file), codes = new Set();
  for (const [b, c] of byFile ?? []) if (b === f || b.endsWith("/" + f) || f.endsWith("/" + b)) for (const x of c) codes.add(x);
  return [...codes];
}
// Errors that say that the source is not valid: tsc's parser and grammar errors (TS1xxx), the
// early errors of JavaScript that its checker reports, and TypeScript syntax in a JavaScript file.
const INVALID = new Set([
  2300, 2323, 2335, 2337, 2393, 2438, 2440, 2451, 2452, 2462, 2481, 2499, 2500, 2523, 2524, 2528, 2566, 2567, // duplicates, misplaced super, yield and await...
  2657, 2660, 2669, 2670, 2699, 2703, 2714, 2754, 2809, 2814, 2815, 2858, 2880, // JSX with no parent, a static field named prototype...
  6504,                                                                   // a .js file that tsc does not read
  5076, 5085, 5086, 5087, 6188, 6189,                                     // ?? with ||, tuple syntax, numeric separators
  17000, 17006, 17007, 17019, 17020, 17021, 18006, 18007, 18011, 18016, 18030, 18041, 18042, 18043, 18058, 18061, 18111, 18112, 18117,
  8002, 8003, 8004, 8005, 8006, 8008, 8009, 8010, 8011, 8012, 8013, 8016, 8017, 8020, 8037, 8038,   // TypeScript in a .js file
]);
const isSyntax = code => code >= 1000 && code < 2000 || INVALID.has(code);

// The configuration whose JavaScript is run: the newest target, then ES modules over CommonJS,
// then the first by name. AMD, System and UMD do not run in wirch.
const TARGETS = ["es3", "es5", "es6", "es2015", "es2016", "es2017", "es2018", "es2019", "es2020", "es2021", "es2022", "es2023", "es2024", "es2025", "esnext"];
function rank(config) {
  const o = Object.fromEntries([...config.slice(1, -1).matchAll(/(\w+)=([^,]+)/g)].map(m => [m[1].toLowerCase(), m[2].toLowerCase()]));
  if (/^(amd|system|umd|none)$/.test(o.module ?? "")) return -Infinity;
  const t = o.target === "es6" ? TARGETS.indexOf("es2015") : TARGETS.indexOf(o.target ?? "esnext");
  return (t < 0 ? TARGETS.length : t) * 10 - (o.module === "commonjs" ? 5 : 0);
}
// The files that tsc wrote, from a .js baseline: the sources come first, under their names.
function outputs(text, inputs) {
  const sections = []; let cur = null;
  for (const line of text.split(/\r?\n/)) {
    const m = /^\/\/\/\/ \[(.+)\]$/.exec(line);
    if (m) { sections.push(cur = { name: m[1], lines: [] }); continue; }
    cur?.lines.push(line);
  }
  let i = 0;
  for (const u of inputs) if (i < sections.length && base(sections[i].name) === base(u.name)) i++;
  return sections.slice(i).map(s => ({ name: s.name, content: s.lines.join("\n").replace(/\n+$/, "\n") }));
}
// The file that tsc wrote for a source file.
function outputOf(outs, name) {
  const stem = base(name).replace(/\.d\.[cm]?ts$|\.[cm]?[jt]sx?$/i, ""), ext = /\.[cm]?[jt]sx?$/i.exec(name)?.[0].toLowerCase();
  if (!ext || /\.d\.[cm]?ts$/i.test(name)) return null;
  const want = ext.includes("m") ? [".mjs"] : ext.includes("c") ? [".cjs"] : ext.endsWith("x") ? [".jsx", ".js"] : [".js"];
  const found = outs.filter(o => want.some(e => base(o.name) === stem + e));
  if (found.length < 2) return found[0] ?? null;
  const dir = slash(name).split("/").slice(0, -1).join("/");
  return found.find(o => slash(o.name).split("/").slice(0, -1).join("/").endsWith(dir)) ?? found[0];
}

// Failures where wirch does what ECMAScript says and tsc does not: they do not count. Each has its reason.
const EXCEPTIONS = new Map([
  ["parse compiler/parameterInitializerBeforeDestructuringEmit.ts", '"use strict" in a function with destructuring or default parameters is an early error'],
  ["parse compiler/nonMergedOverloads.ts", "var f and function f in the same module are a duplicate declaration"],
  ["parse compiler/jsdocThisTagWithThisParameter.ts", "this cannot be a parameter name in a .js file"],
  ["parse compiler/alwaysStrictNoImplicitUseStrict.ts", "var arguments is an early error in strict mode, which @alwaysStrict asks for (tsc 7 has no baseline for the case)"],
  ["parse conformance/classes/members/privateNames/privateNameImplicitDeclaration.ts", "#x outside a class is an early error"],
  ["parse conformance/salsa/privateIdentifierExpando.ts", "#bar outside a class is an early error"],
  ["run compiler/classExpressionWithStaticProperties3.ts", "tsc's JavaScript shares one variable between the classes of a loop: 4 4 4 where ECMAScript gives 0 2 4"],
  ["run compiler/classExpressionWithStaticPropertiesES63.ts", "tsc's JavaScript shares one variable between the classes of a loop: 4 4 4 where ECMAScript gives 0 2 4"],
  ["run compiler/jsFileCompilationLetDeclarationOrder2.ts", 'tsc adds "use strict" to a .js file that had none, which changes what it does'],
  ["run compiler/declarationQuotedMembers.ts", "a name that is only declared (declare const) is read: tsc's CommonJS reads exports.mapped, which is undefined; in the ES module that the file is, the name is not defined"],
  ["run compiler/reverseMappedTypeDeepDeclarationEmit.ts", "a name that is only declared (declare const) is read: tsc's CommonJS reads exports.SimpleStringValidator, which is undefined; in the ES module that the file is, the name is not defined"],
  ["run compiler/constEnumNoPreserveDeclarationReexport.ts", "a const enum of a .d.ts file: tsc puts its values in the other file; wirch, like Bun, compiles each file alone"],
  ["run compiler/requireOfJsonFileWithTraillingComma.ts", "tsc reads JSON with a trailing comma and writes it without one; Bun and wirch refuse it, as JSON.parse does"],
  ["run conformance/jsdoc/declarations/jsDeclarationsPackageJson.ts", "tsc reads JSON with a trailing comma and writes it without one; Bun and wirch refuse it, as JSON.parse does"],
]);
// An exception by the case alone, whatever its configuration
const exceptionOf = k => EXCEPTIONS.has(k) ? k : EXCEPTIONS.has(k.replace(/ \(.*\)$/, "")) ? k.replace(/ \(.*\)$/, "") : null;

// The options of a configuration, "(target=es2015,module=esnext)", by their names in lower case
const optionsOf = config => Object.fromEntries([...(config ?? "").slice(1, -1).matchAll(/(\w+)=([^,]+)/g)].map(m => [m[1].toLowerCase(), m[2].toLowerCase()]));
// The options of tsconfig.json that change what wirch does with a case, written with their tsc names
const TSCONFIG = { target: "target", experimentaldecorators: "experimentalDecorators", emitdecoratormetadata: "emitDecoratorMetadata", usedefineforclassfields: "useDefineForClassFields" };

// --- read the cases ---
removeTree(tmp); mkdirs(tmp);
const t0 = Date.now(), cases = [], toCheck = []; let notRun = 0;   // [{ file, mode, error }]
const queueCheck = (name, item) => { item.mode = mode(name); toCheck.push(item); };
for (const suite of ["compiler", "conformance"]) {
  const top = join(data, "tests", "cases", suite), ref = join(data, "baselines", "reference", suite);
  for (const path of walk(top)) {
    const rel = path.slice(top.length + 1).replace(/\\/g, "/");
    if (filter && !`${suite}/${rel}`.includes(filter)) continue;
    const { text: source, order } = loadText(path), directives = {};
    for (const m of source.matchAll(/^\/{2}\s*@(\w+)\s*:\s*([^\r\n]*)/gm)) directives[m[1].toLowerCase()] = m[2].trim().toLowerCase();
    // tsc 7 no longer runs cases whose only module kinds are System, AMD, UMD or none
    if (directives.module && directives.module.split(/\s*,\s*/).every(m => /^(system|amd|umd|none)$/.test(m))) { notRun++; continue; }
    const name = base(rel).replace(/\.(ts|tsx|js)$/, ""), files = units(path, source), errors = errorBaselines(ref, name), read = program(ref, name);
    const js = baselines(ref, name).filter(n => n.endsWith(".js")).map(n => ({ n, config: n.slice(name.length, -3) })).sort((a, b) => rank(b.config) - rank(a.config) || (a.config < b.config ? -1 : a.config > b.config ? 1 : 0))[0];
    const config = js && rank(js.config) > -Infinity ? js.config : null, outs = config !== null ? outputs(std.loadFile(join(ref, js.n)), files.filter(f => !f.link)) : [];
    const at = join(tmp, suite, rel.replace(/\.(ts|tsx|js)$/, "").replaceAll("/", sep)), c = { name: `${suite}/${rel}`, at, config, files: [] };
    // Not run: a case that tsc compiles with errors, whose JavaScript does not say how the source
    // should behave, and one whose output changes from run to run.
    c.noRun = config !== null && errors.has(config) ? "tsc errors" : /Math\.random|Date\.now|new Date\(\)/.test(source) ? "random output" : null;
    // The options of the configuration that matter to wirch go in a tsconfig.json, which wirch reads as
    // Bun does, so that it runs the case as tsc compiled it. A list in a directive is the choice of
    // the configuration.
    const chosen = optionsOf(config), compilerOptions = {};
    for (const [k, v] of Object.entries(TSCONFIG)) {
      const value = chosen[k] ?? (directives[k] && !directives[k].includes(",") ? directives[k] : undefined);
      if (value !== undefined) compilerOptions[v] = k === "target" ? value : value === "true";
    }
    if (Object.keys(compilerOptions).length && !files.some(f => base(f.name).toLowerCase() === "tsconfig.json"))
      write(join(at, "ts", "tsconfig.json"), JSON.stringify({ compilerOptions }, null, 2) + "\n");
    for (const f of files) {
      const lang = language(f.name), file = join(at, "ts", safe(f.name) || "index.ts");
      // a case in UTF-16 keeps its encoding, so that wirch reads it as tsc did
      if (order && files.length === 1) writeUtf16(file, f.content, order); else write(file, f.content);
      if (f.link || !lang || !inProgram(read, f.name)) continue;
      // the configuration in which tsc reads the file best: the one with the fewest syntax errors
      let codes = null;
      for (const byFile of errors.values()) { const k = codesOf(byFile, f.name); if (!codes || k.filter(isSyntax).length < codes.filter(isSyntax).length) codes = k; }
      codes ??= [];
      const out = outputOf(outs, f.name), entry = { name: f.name, file, codes, clean: !codes.some(isSyntax), error: undefined, out: null };
      if (out) { entry.out = { file: join(at, "js", safe(out.name)), error: undefined }; write(entry.out.file, out.content); }
      if (entry.clean) { queueCheck(f.name, entry); if (entry.out && language(out.name)) queueCheck(out.name, entry.out); }
      c.files.push(entry);
    }
    // the other files that tsc wrote, which the main file may import
    for (const o of outs) { const file = join(at, "js", safe(o.name)); if (!exists(file)) write(file, o.content); }
    cases.push(c);
  }
}

// --- parse: one process compiles a batch of files; if it ends before them all, the rest go one at a time ---
async function check(list) {
  const listFile = join(tmp, `list-${runs}-${Math.random().toString(36).slice(2)}.txt`), byPath = new Map(list.map(e => [e.file, e]));
  std.writeFile(listFile, list.map(e => `${e.mode} ${e.file}`).join("\n"));
  const r = await slot(() => run([CHECK, listFile], 120000));
  os.remove(listFile);
  for (const line of r.out.split("\n")) if (line) { const [p, e, script] = JSON.parse(line); const entry = byPath.get(p); if (entry) { entry.error = e; entry.script = script; } }
  const left = list.filter(e => e.error === undefined);
  if (!left.length) return;
  if (list.length === 1) { left[0].error = `crash: exit ${r.code} ${r.err.split("\n")[0]}`; return; }
  await Promise.all(left.map(e => check([e])));
}
const tasks = [];
for (let i = 0; i < toCheck.length; i += 250) tasks.push(check(toCheck.slice(i, i + 250)));
await Promise.all(tasks);

// A module that is not there, a link error or an error in an imported file is not this file's:
// the file compiled. Nor are the checks of the host when it loads a module: its import attributes and type.
const loads = e => e === null || /^elsewhere: |^ReferenceError: could not load module|^SyntaxError: (Could not find export|Missing '|ambiguous|import attribute '.*' is not supported|Source phase import object is not defined)|^TypeError: unsupported module type/i.test(e);
const label = (c, f) => `${c.name}${c.files.length > 1 ? ` [${f.name}]` : ""}`;
let files = 0, passed = 0, invalid = 0, scripts = 0; const failures = [], measured = new Set();
for (const c of cases) for (const f of c.files) {
  if (!f.clean) continue;
  if (!loads(f.error) && f.out && f.out.error !== undefined && !loads(f.out.error)) { invalid++; f.invalid = true; continue; }
  // valid as a script, which tsc reads it as, but not as the module that wirch (and Bun) read it as
  if (!loads(f.error) && f.script) { scripts++; f.invalid = true; continue; }
  files++; measured.add(`parse ${label(c, f)}`);
  if (loads(f.error)) passed++;
  else failures.push(`parse ${label(c, f)}: ${f.error}${f.codes.length ? ` {tsc: ${f.codes.join(" ")}}` : ""}`);
}
const parseLine = `parse: ${passed} of ${files} files compile (${(passed / files * 100).toFixed(2)}%); not counted: ${invalid} that are not valid JavaScript without their types, ${scripts} that are only valid as scripts`;

// --- run: the main file of each case, as TypeScript and as tsc's JavaScript ---
// What is compared: the output, the exit code and the kind of error. Not the error's message: it
// quotes the source, which is not the same in the two files.
const tidy = (r, dir) => {
  const strip = s => s.replaceAll(dir + sep, "").replaceAll(dir.replaceAll("\\", "/") + "/", "");
  const err = strip(r.err).split("\n").find(l => l.trim() && !/^\s+at /.test(l)) ?? "";
  return { out: strip(r.out), err, kind: /^\w*/.exec(err)[0], code: r.code };
};
// JavaScript that cannot run in wirch: a module that is not in the case (by import or require).
// Nor does JavaScript that needs tsc's helpers (__decorate...) or the JSX factory of its configuration,
// or that tsc wrote from source with errors and does not compile.
const unrunnable = r => /^(ReferenceError: (require|exports|module|define|System|React|h|jsx|_jsx\w*|tslib|__\w+) is not defined|ReferenceError: could not load module|Error: Cannot find module|SyntaxError|TypeError: .*evaluating '[\w.]*React\.createElement)/.test(r.err);
let ran = 0, same = 0, skipped = 0; const leftOut = {};
if (!parseOnly) {
  const jobsRun = [];
  for (const c of cases) {
    const main = c.files.findLast(f => f.out);
    if (!main || !c.files.every(f => f.clean && loads(f.error))) continue;
    if (c.noRun) { leftOut[c.noRun] = (leftOut[c.noRun] ?? 0) + 1; continue; }
    jobsRun.push(slot(async () => {
      const js = await run([main.out.file], 10000, join(c.at, "js")), ts = await run([main.file], 10000, join(c.at, "ts"));
      // a case that never ends stops on the time limit or on the memory cap, whichever comes first
      const endless = r => r.timedOut || /^InternalError: out of memory/m.test(r.err);
      if (endless(js) && endless(ts)) { ran++; same++; return; }
      if (unrunnable(js)) { skipped++; return; }
      ran++; measured.add(`run ${c.name}${c.config ? ` ${c.config}` : ""}`);
      const a = tidy(ts, join(c.at, "ts")), b = tidy(js, join(c.at, "js"));
      if (a.out === b.out && a.kind === b.kind && a.code === b.code) { same++; return; }
      const diff = a.code !== b.code || a.kind !== b.kind ? `exit ${a.code} ${JSON.stringify(a.err)}, tsc's JavaScript: exit ${b.code} ${JSON.stringify(b.err)}` : `output ${JSON.stringify(a.out.slice(0, 200))}, tsc's JavaScript: ${JSON.stringify(b.out.slice(0, 200))}`;
      failures.push(`run ${c.name}${c.config ? ` ${c.config}` : ""}: ${diff}`);
    }));
  }
  await Promise.all(jobsRun);
}

// the exceptions go apart, with their reasons
const excepted = [];
for (let i = failures.length - 1; i >= 0; i--) { const k = exceptionOf(/^(.+?): /.exec(failures[i])?.[1] ?? ""); if (k) { excepted.push(k); failures.splice(i, 1); } }
const exceptionPasses = [...EXCEPTIONS.keys()].filter(k => [...measured].some(m => exceptionOf(m) === k) && !excepted.includes(k));
failures.sort();
const text = failures.join("\n") + (failures.length ? "\n" : ""), knownFile = join(here, "typescript_errors.txt");
if (verbose) for (const f of failures) console.log(f);
if (outFile) std.writeFile(outFile, text);
// known failures, by what failed: "parse compiler/a.ts [b.ts]", "run compiler/c.ts (target=es2015)"
const key = line => /^(.+?): /.exec(line)?.[1] ?? line, known = new Map();
for (const line of (std.loadFile(knownFile) ?? "").split("\n")) if (line) known.set(key(line), line);
const fresh = failures.filter(f => !known.has(key(f))), now = new Set(failures.map(key));
const fixed = [...known].filter(([k]) => measured.has(k) && !now.has(k)).map(([, line]) => line);
for (const f of fresh) console.log(`new: ${f}`);
for (const f of fixed) console.log(`fixed: ${f}`);
for (const k of exceptionPasses) console.log(`exception that passes: ${k} (remove it from EXCEPTIONS)`);
console.log(`${cases.length} cases, and ${notRun} for System, AMD, UMD or none, which tsc 7 does not run`);
console.log(parseLine);
if (!parseOnly) console.log(`run: ${same} of ${ran} cases behave as tsc's JavaScript (${(same / ran * 100).toFixed(2)}%); ${skipped} more have JavaScript that wirch does not run; left out: ${Object.entries(leftOut).map(([k, n]) => `${n} with ${k}`).join(", ") || "none"}`);
console.log(`exceptions, where wirch follows ECMAScript and tsc does not: ${excepted.length} of ${EXCEPTIONS.size}`);
console.log(`known failures: ${failures.length - fresh.length}, new: ${fresh.length}, fixed: ${fixed.length}; ${((Date.now() - t0) / 1000).toFixed(0)} s`);
if (update) { if (filter || parseOnly) console.log("-u needs a whole run, without -f and -p"); else std.writeFile(knownFile, text); }
removeTree(tmp);
std.exit(fresh.length || fixed.length || exceptionPasses.length ? 1 : 0);
