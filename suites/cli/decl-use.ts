import type Node from "./decl.d.ts";
import { parse } from "./decl.d.ts";
const n: Node = { kind: "leaf" };
const f: typeof parse | null = null;
console.log(n.kind, f);
