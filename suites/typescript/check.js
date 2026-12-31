// Compiles files without running them, as wirch reads them: output/bin/wirch check.js list
// Each line of list is a mode and a path. std.evalScript gets the path as the file name, which
// gives the language (.ts, .d.ts, .tsx, .js...) and the folder of relative imports. "m" compiles
// the file as a module, "s" as a script, "d" as wirch decides for a .js, .cjs or .cts file: a
// script, or a module if it only compiles as one, and "t" as it decides for a .ts or .tsx file:
// a script, or a module if it does not compile as one. Prints one JSON line per file: [path, null] or
// [path, "SyntaxError: message (line:column)", compiles as a script]. An error in another file,
// one that the file imports, is reported as "elsewhere: ..."; it is not this file's.
import * as std from "qjs:std";
import * as os from "qjs:os";

const compile = (source, path, module) => std.evalScript(source, { compile_only: true, compile_module: module, filename: path });
const tryCompile = (source, path, module) => { try { compile(source, path, module); return null; } catch (e) { return e; } };
// The first place in the stack, when it is a source file; an error with no place of its own
// starts at evalScript, called from this file.
// Only the frames above evalScript are the compiled source's: an error with none, such as an
// undeclared private name, has no place of its own. Paths are compared with / for \ and, on
// Windows, in either case.
const same = p => (os.platform === "win32" ? p.replaceAll("\\", "/").toLowerCase() : p);
function describe(e, path) {
  const own = (e?.stack ?? "").split(/^\s+at evalScript \(native\)$/m)[0], text = `${e?.name}: ${e?.message}`;
  const at = /^\s+at (?:.* \()?(.*?):(\d+):(\d+)\)?$/m.exec(own);
  if (!at) return text;
  return same(at[1]) === same(path) ? `${text} (${at[2]}:${at[3]})` : `elsewhere: ${text} (${at[1]})`;
}
// The text of a file as wirch reads a source: UTF-8, or UTF-16 after a byte order mark.
function load(path) {
  const bytes = std.loadFile(path, { binary: true });
  if (!bytes) return "";
  const le = bytes[0] === 0xff && bytes[1] === 0xfe, be = bytes[0] === 0xfe && bytes[1] === 0xff;
  if (!le && !be) return std.loadFile(path) ?? "";
  let text = "";
  for (let i = 2; i + 1 < bytes.length; i += 2) text += String.fromCharCode(le ? bytes[i] | bytes[i + 1] << 8 : bytes[i] << 8 | bytes[i + 1]);
  return text;
}
for (const line of std.loadFile(scriptArgs[1]).split("\n")) {
  if (!line) continue;
  const mode = line[0], path = line.slice(2);
  let source = load(path);
  if (source.charCodeAt(0) === 0xfeff) source = source.slice(1);
  let error = tryCompile(source, path, mode === "m");
  if (error && mode === "t") error = tryCompile(source, path, true);
  if (error && mode === "d") {
    const module = tryCompile(source, path, true);
    // the script's error, unless the source only fails as a module or reads as one
    error = module && (/\b(import|export)\b/.test(source) || !(error instanceof SyntaxError)) ? module : module && error;
  }
  print(JSON.stringify(error ? [path, describe(error, path), mode === "m" && !tryCompile(source, path, false)] : [path, null]));
}
