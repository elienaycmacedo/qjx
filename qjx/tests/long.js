import * as std from "qjs:std"; import * as os from "qjs:os";
let base = scriptArgs[1], d = base, made = [d]; os.mkdir(d);
for (let i = 0; i < 6; i++) { d += "/folder_with_a_very_long_name_number_" + i + "_xxxxxxxxxxxx"; made.push(d); os.mkdir(d); }
const put = (n, t) => { const f = std.open(n, "w"); f.puts(t); f.close(); };
put(d + "/m.js", "export const v = 7;\n"); put(d + "/s.js", 'import { v } from "./m.js"; print(v, (await import("./m.js")).v);\n');
// Windows also takes backslashes, and its shell wants the whole command line in quotes.
const win = os.platform === "win32";
for (const D of win ? [d, d.replaceAll("/", "\\")] : [d]) {
  const b = D.includes("/") ? "/" : "\\";
  print(d.length > 260, std.popen(win ? `""${scriptArgs[2]}" "${D + b}s.js""` : `"${scriptArgs[2]}" "${D + b}s.js"`, "r").readAsString().trim(), std.loadFile(D + b + "m.js").length, os.stat(D + b + "m.js")[1], os.readdir(D)[0].filter(x => x[0] !== ".").sort().join());
  print(os.mkdir(D + b + "n"), os.rename(D + b + "n", D + b + "n2"), os.remove(D + b + "n2"), os.stat(D + b + "n2")[1]);
}
os.remove(d + "/m.js"); os.remove(d + "/s.js"); print(made.reverse().map(x => os.remove(x)).join(""));
