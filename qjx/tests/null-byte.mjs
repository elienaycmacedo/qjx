import * as std from "qjs:std"; import * as os from "qjs:os";
const exec = os.exec ?? (() => { throw TypeError("null bytes"); });   // Windows has no os.exec
const Z = "null-byte.mjs\0x", r = [];
for (const f of [() => std.open(Z, "r"), () => std.loadFile(Z), () => std.writeFile(Z, ""), () => std.loadScript(Z), () => std.popen("ver\0x", "r"), () => std.open("null-byte.mjs", "r\0x"), () => std.popen("ver", "r\0x"), () => std.fdopen(0, "r\0x"), () => std.getenv("PATH\0x"), () => std.setenv("a", "b\0c"), () => std.setenv("a\0b", "c"), () => std.unsetenv("a\0b"),
  () => os.open(Z, os.O_RDONLY), () => os.stat(Z), () => os.remove(Z), () => os.rename(Z, "b"), () => os.rename("missing", "b\0"), () => os.readdir(".\0x"), () => os.chdir(".\0x"), () => os.mkdir("d\0x"), () => os.realpath(Z), () => os.utimes(Z, 0, 0),
  () => exec(["missing\0x"]), () => exec(["missing"], { cwd: ".\0x" }), () => exec(["missing"], { env: { a: "\0" } }), () => exec(["missing"], { env: { "a\0b": "c" } }), () => new os.Worker("./null-byte.mjs\0x")]) try { f(); r.push("passed"); } catch (e) { r.push(e.name === "TypeError" && /null bytes/.test(e.message) ? "." : e.message); }
print(r.join("")); for (const n of ["./sum.js\0.png", "./null-byte.mjs\0x", "qjs:os\0x"]) await import(n).then(() => print("opened"), e => print(e.name));
print(JSON.stringify([std.sprintf("[%s]", "a\0b"), std.sprintf("[%6s]", "a\0b"), std.sprintf("[%-6s]", "a\0b"), std.sprintf("[%*s]", -6, "a\0b"), std.sprintf("[%.2s]", "a\0b"), std.sprintf("[%5.2s]", "a\0b")]));
