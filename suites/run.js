// Runs Wirch's test suites, in the order a change is checked, and writes one log for them all.
// `zig build test` builds what the suites need, downloads their data to output/tmp/, and runs
// this file with wirch:
//
//   output/bin/wirch suites/run.js --zig ZIG [step...]
//
// Steps: cli, typescript, engine, static, test262 (the default: all five), and bench, which runs
// only when asked. Every step runs even when an earlier one fails. The log,
// output/log/test-<os>.log (bench-<os>.log for a run of bench alone), starts with the commit and
// a summary, and the output of each step follows; the exit code is 1 when a step failed.
//
// bench builds another commit (WIRCH_BENCH_BASE, origin/main by default) in output/tmp/bench-base,
// runs suites/bench/run.js on both builds in the same rounds, and keeps the results in
// output/log/bench-<os>.json.
import * as std from "qjs:std";
import * as os from "qjs:os";

const WIN = os.platform === "win32", sep = WIN ? "\\" : "/", EXE = WIN ? ".exe" : "";
const OS = WIN ? "windows" : os.platform === "darwin" ? "macos" : "linux";
const join = (...p) => p.join(sep), exists = p => os.stat(p)[1] === 0;
const root = os.realpath(join(import.meta.dirname, ".."))[0];
const bin = join(root, "output", "bin"), logs = join(root, "output", "log"), tmp = join(root, "output", "tmp");
const tool = name => join(bin, name + EXE);
const DEFAULT = ["cli", "typescript", "engine", "static", "test262"], ALL = [...DEFAULT, "bench"];

let zig = "zig";
const steps = [];
for (let i = 1; i < scriptArgs.length; i++) {
  if (scriptArgs[i] === "--zig") zig = scriptArgs[++i];
  else steps.push(scriptArgs[i]);
}
// zig build can keep its configuration, and with it the path of the zig that ran it, from an
// earlier run: on CI that zig was unpacked in a temporary folder that is gone. Then the zig of
// the launcher (WIRCH_ZIG, set by build.sh and build.bat) or the one on the PATH runs instead.
if (/[\\/]/.test(zig) && !exists(zig)) zig = std.getenv("WIRCH_ZIG") || "zig";
for (const s of steps) if (!ALL.includes(s)) { std.err.puts(`unknown step: ${s} (steps: ${ALL.join(" ")})\n`); std.exit(2); }
for (const d of [logs, tmp]) if (!exists(d)) os.mkdir(d);

const details = [], summary = [];
let failed = 0;
const note = s => { details.push(s); std.out.puts(s + "\n"); std.out.flush(); };

// Runs a program with its output (stdout and stderr together) in a file, and shows that output
// as it grows, unless quiet; returns the exit code and the output for the log: with \r turned
// into \n, without terminal colors and without run-test262's progress lines (0/1234/0).
function exec(argv, cwd = root, quiet = false) {
  const file = join(tmp, "step.out"), fd = os.open(file, os.O_WRONLY | os.O_CREAT | os.O_TRUNC);
  let pid;
  try {
    pid = os.exec(argv, { block: false, cwd, stdout: fd, stderr: fd });
  } catch (e) {
    os.close(fd);
    return { code: 127, out: `could not run ${argv[0]}: ${e}\n` };
  }
  os.close(fd);
  const f = std.open(file, "rb"), buf = new ArrayBuffer(1 << 16);
  const pump = () => {
    for (let n; (n = f.read(buf, 0, buf.byteLength)) > 0;) if (!quiet) { std.out.write(buf, 0, n); std.out.flush(); }
  };
  let code = null;
  while (code === null) {
    const [ret, status] = os.waitpid(pid, os.WNOHANG);
    if (ret === pid) code = status & 0x7f ? 128 + (status & 0x7f) : (status >> 8) & 0xff;
    else os.sleep(50);
    pump();
  }
  f.close();
  const out = (std.loadFile(file) ?? "").replaceAll("\r\n", "\n").replaceAll("\r", "\n")
    .replace(/\x1b\[[0-9;]*m/g, "").split("\n").filter(l => !/^\d+\/\d+\/\d+\s*$/.test(l)).join("\n");
  os.remove(file);
  return { code, out };
}

// step(name, check, argv, cwd): runs argv, keeps its output and records PASS or FAIL. check reads
// the output and says whether it passed, after a zero exit code; null when the code decides.
// argv can also be a function that runs several programs and returns { code, out }.
function step(name, check, argv, cwd) {
  const begin = Date.now();
  note("");
  note(`===== ${name}${typeof argv === "function" ? "" : ": " + argv.join(" ")}`);
  const { code, out } = typeof argv === "function" ? argv() : exec(argv, cwd);
  details.push(out.replace(/\n$/, ""));
  const ok = code === 0 && (!check || check(out));
  if (!ok) failed++;
  const secs = Math.round((Date.now() - begin) / 1000);
  summary.push(`${name.padEnd(12)} ${(ok ? "PASS" : "FAIL").padEnd(4)} ${String(secs).padStart(5)}s  ${short(out)}`);
  note(`===== ${name}: ${ok ? "PASS" : "FAIL"} (exit ${code}, ${secs}s)`);
  return ok;
}

// The short form of a step's result, for the summary: for the TypeScript suite, its counts and
// new failures; otherwise the last lines that read like a result.
function short(out) {
  const lines = out.split("\n");
  if (lines.some(l => l.startsWith("known failures:"))) {
    const parts = [];
    for (const l of lines) {
      let m = /^(parse|run): (\d+) of (\d+) [^(]*(\([0-9.]+%\))/.exec(l);
      if (m) parts.push(`${m[1]} ${m[2]}/${m[3]} ${m[4]}`);
      m = /^known failures: \d+, (new: \d+)/.exec(l);
      if (m) parts.push(m[1]);
    }
    return parts.join(" ").slice(0, 150);
  }
  return lines.filter(l => /Result:|pass|parse:|run:|error|against base:/.test(l)).slice(-2).join(" ").slice(0, 150);
}

// run-test262 exits with 0 even when a test fails: its summary decides.
const checkTest262 = out => /Result: /.test(out) && !/Result: .*(new|fixed)/.test(out);
// quickjs-ng's own tests: any line but the excluded files, the progress counts and the summary is a failure.
const checkEngine = out => !out.split("\n").some(l => /\S/.test(l) && !/^(ignoring |Result: |\+ |[0-9]+\/[0-9]+\/[0-9]+\s*$)/.test(l));

function capture(argv) {
  const r = exec(argv, root, true);
  return r.code === 0 ? r.out.trim() : "";
}

// bench: the base commit is checked out in a worktree and built there, then both builds run
// suites/bench/run.js in the same rounds.
function bench() {
  const base = std.getenv("WIRCH_BENCH_BASE") ?? "origin/main", dir = join(tmp, "bench-base");
  // a base from before the one executable has qjts, and one from before the move to output/ has
  // its executables in binary/, with qjs for qjts
  const baseExe = () => [join(dir, "output", "bin", "wirch" + EXE), join(dir, "output", "bin", "qjts" + EXE), join(dir, "binary", "qjs" + EXE)].find(exists);
  const built = step("bench-build", null, () => {
    let out = "";
    const run = (argv, cwd) => {
      note(`+ ${argv.join(" ")}`);
      const r = exec(argv, cwd);
      out += `+ ${argv.join(" ")}\n${r.out}`;
      return r.code;
    };
    let code = run(["git", "rev-parse", "--verify", `${base}^{commit}`]);
    if (!code) code = exists(dir) ? run(["git", "-C", dir, "checkout", "-q", "--detach", base]) : run(["git", "worktree", "add", "-q", "--detach", dir, base]);
    if (!code) code = run([zig, "build", "bench"], dir);
    if (!code && !baseExe()) code = run([zig, "build"], dir);
    return { code, out };
  });
  if (!built) return;
  const exe = baseExe(), embed = join(exe.slice(0, exe.lastIndexOf(sep)), "bench-embed" + EXE);
  const args = [tool("wirch"), join(root, "suites", "bench", "run.js"), "--base", exe];
  if (exists(embed)) args.push("--base-embed", embed);
  args.push("--save", join(logs, `bench-${OS}.json`));
  step("bench", null, args);
}

// A step whose suite needs data from elsewhere: `zig build fetch-NAME` downloads it to output/tmp/
// first (once; it is kept there), then argv runs.
function withData(name, argv, cwd) {
  return () => {
    const fetch = [zig, "build", `fetch-${name}`];
    note(`+ ${fetch.join(" ")}`);
    const r = exec(fetch);
    if (r.code) return r;
    note(`+ ${argv.join(" ")}`);
    const t = exec(argv, cwd);
    return { code: t.code, out: r.out + t.out };
  };
}

const started = Date.now();
for (const s of steps.length ? steps : DEFAULT) {
  switch (s) {
    case "cli": step("cli", null, [tool("wirch"), join(root, "suites", "cli", "run.js")]); break;
    case "typescript": step("typescript", null, withData("typescript", [tool("wirch"), join(root, "suites", "typescript", "run.js")])); break;
    case "engine":
      step("api-test", null, [tool("api-test")]);
      step("engine", checkEngine, [tool("run-test262-core"), "-c", join(root, "suites", "engine", "tests.conf")]);
      break;
    case "static": step("static", null, [zig, "build", "static"]); break;
    case "test262": step("test262", checkTest262, withData("test262", [tool("run-test262"), "-c", "test262.conf", "-a"], join(root, "suites", "test262"))); break;
    case "bench": bench(); break;
  }
}

const commit = capture(["git", "rev-parse", "HEAD"]), branch = capture(["git", "rev-parse", "--abbrev-ref", "HEAD"]);
const dirty = capture(["git", "status", "--porcelain", "--untracked-files=no"]);
const system = (WIN ? capture(["cmd", "/c", "ver"]) : capture(["uname", "-srm"])) || os.platform;
const log = [
  "Wirch test run",
  `commit:  ${commit} (${branch})`,
  ...(dirty ? ["         with local changes"] : []),
  `system:  ${system}`,
  `date:    ${new Date().toISOString().slice(0, 16).replace("T", " ")} UTC, ${Math.round((Date.now() - started) / 1000)}s in all`,
  `result:  ${failed ? `${failed} step(s) failed` : "all steps passed"}`,
  "",
  ...summary,
  "",
  "----- output of each step -----",
  ...details,
  "",
].join("\n");
// a run of bench alone keeps its own log, so that it does not replace the log of the suites
const path = join(logs, `${steps.length && steps.every(s => s === "bench") ? "bench" : "test"}-${OS}.log`), f = std.open(path, "w");
f.puts(log);
f.close();
std.out.puts(`\n${summary.join("\n")}\n\nLog: ${path}\n`);
std.exit(failed ? 1 : 0);
