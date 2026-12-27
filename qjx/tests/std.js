import * as std from "qjs:std"; import * as os from "qjs:os"; import * as bjson from "qjs:bjson";
const d = scriptArgs[1], f = d + "/ação.txt";
std.writeFile(f, "linha 1\nlinha 2\n"); const h = std.open(f, "r"); print(h.getline(), h.getline(), h.getline()); h.close();
print(std.loadFile(f).length, os.stat(f)[0].size, os.readdir(d)[0].includes("ação.txt")); print(os.remove(f), std.loadFile(f));
print(std.sprintf("%05d %s %.2f", 42, "x", 1.5), std.getenv("QJS_NAO_TEM"), typeof os.getcwd()[0]);
print(JSON.stringify(bjson.read(bjson.write({ a: [1, "é", null] }), 0, bjson.write({ a: [1, "é", null] }).byteLength)));
print(typeof process, typeof Buffer, typeof Bun, typeof require, typeof navigator, navigator.userAgent.split("/")[0]);
const p = std.popen("echo popen", "r"); print(p.getline().trim()); p.close();
const ordem = []; os.setTimeout(() => { ordem.push("t2"); print(ordem.join(" ")); }, 30); os.setTimeout(() => ordem.push("t1"), 5); Promise.resolve().then(() => ordem.push("m")); ordem.push("s");
