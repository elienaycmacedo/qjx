import * as s1 from "./lib/names.json" with { type: "json" }; import * as s2 from "./lib/names.json"; import d, { a, "café au lait" as ce } from "./lib/names.json" with { type: "json" }; import { b as bb } from "./lib/names2.mjs";
const v = await import("./lib/bom.json", { with: { type: "json" } }), t = await import("./lib/names.json", { with: { type: "text" } });
print(Object.keys(s1), Object.keys(s2), a, ce, bb[0], d.default, Object.keys(v), Object.keys(t));
