// Compiles files without running them, as qjx would read them: binary/qjx [--ts] [--jsx] check.js list
// --ts and --jsx choose the language, since they apply to std.evalScript. Each line of list is a
// mode and a path: "m" compiles the file as a module, "s" as a script, and "d" as qjx decides for
// a .js file (a script, or a module if it only compiles as one). Prints one JSON line per file:
// [path, null] or [path, "SyntaxError: message (line:column)", compiles as a script].
import * as std from "qjs:std";

const compile = (source, module) => std.evalScript(source, { compile_only: true, compile_module: module });
const where = e => /<evalScript>:(\d+:\d+)/.exec(e?.stack ?? "")?.[1];
const describe = e => { const at = where(e); return `${e?.name}: ${e?.message}${at ? ` (${at})` : ""}`; };
const tryCompile = (source, module) => { try { compile(source, module); return null; } catch (e) { return e; } };
for (const line of std.loadFile(scriptArgs[1]).split("\n")) {
  if (!line) continue;
  const mode = line[0], path = line.slice(2);
  let source = std.loadFile(path) ?? "";
  if (source.charCodeAt(0) === 0xfeff) source = source.slice(1);
  let error = tryCompile(source, mode === "m");
  if (error && mode === "d") {
    const module = tryCompile(source, true);
    // the script's error, unless the source only fails as a module or reads as one
    error = module && (/\b(import|export)\b/.test(source) || !(error instanceof SyntaxError)) ? module : module && error;
  }
  print(JSON.stringify(error ? [path, describe(error), mode === "m" && !tryCompile(source, false)] : [path, null]));
}
