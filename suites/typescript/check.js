// Compiles files without running them, as qjx reads them: binary/qjx check.js list
// Each line of list is a mode and a path. std.evalScript gets the path as the file name, which
// gives the language (.ts, .d.ts, .tsx, .js...) and the folder of relative imports. "m" compiles
// the file as a module, "s" as a script, and "d" as qjx decides for a .js, .cjs or .cts file: a
// script, or a module if it only compiles as one. Prints one JSON line per file: [path, null] or
// [path, "SyntaxError: message (line:column)", compiles as a script]. An error in another file,
// one that the file imports, is reported as "elsewhere: ..."; it is not this file's.
import * as std from "qjs:std";

const compile = (source, path, module) => std.evalScript(source, { compile_only: true, compile_module: module, filename: path });
const tryCompile = (source, path, module) => { try { compile(source, path, module); return null; } catch (e) { return e; } };
// The first place in the stack, when it is a source file; an error with no place of its own
// starts at evalScript, called from this file.
function describe(e, path) {
  const at = /^\s+at (?:.* \()?(.*?):(\d+):(\d+)\)?$/m.exec(e?.stack ?? ""), text = `${e?.name}: ${e?.message}`;
  if (!at || import.meta.filename.endsWith(at[1])) return text;
  return at[1] === path ? `${text} (${at[2]}:${at[3]})` : `elsewhere: ${text} (${at[1]})`;
}
for (const line of std.loadFile(scriptArgs[1]).split("\n")) {
  if (!line) continue;
  const mode = line[0], path = line.slice(2);
  let source = std.loadFile(path) ?? "";
  if (source.charCodeAt(0) === 0xfeff) source = source.slice(1);
  let error = tryCompile(source, path, mode === "m");
  if (error && mode === "d") {
    const module = tryCompile(source, path, true);
    // the script's error, unless the source only fails as a module or reads as one
    error = module && (/\b(import|export)\b/.test(source) || !(error instanceof SyntaxError)) ? module : module && error;
  }
  print(JSON.stringify(error ? [path, describe(error, path), mode === "m" && !tryCompile(source, path, false)] : [path, null]));
}
