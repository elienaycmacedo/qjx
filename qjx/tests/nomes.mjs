import * as s1 from "./lib/nomes.json" with { type: "json" }; import * as s2 from "./lib/nomes.json"; import d, { a, "com espaço" as ce } from "./lib/nomes.json" with { type: "json" }; import { b as bb } from "./lib/nomes2.mjs";
const v = await import("./lib/bom.json", { with: { type: "json" } }), t = await import("./lib/nomes.json", { with: { type: "text" } });
print(Object.keys(s1), Object.keys(s2), a, ce, bb[0], d.default, Object.keys(v), Object.keys(t));
