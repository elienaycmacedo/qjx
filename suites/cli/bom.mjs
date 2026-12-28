import j from "./lib/bom.json"; import k from "./lib/bom.json" with { type: "json" };
print(JSON.stringify(j), k.a[1] === j.a[1], (await import("./lib/bom.json")).default.a.length);
