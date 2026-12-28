import { sum, Color, type Nothing } from "./lib/sum.ts";
import data from "./lib/data.json" with { type: "json" };
import text from "./lib/text.txt" with { type: "text" };
import bytes from "./lib/bytes.bin" with { type: "bytes" };
interface P { name: string }
class A<T> { constructor(private readonly v: T) {} get(): T { return this.v; } }
const p = { name: "z" } satisfies P;
console.log(sum(1, 2), Color.Green, Color[3], new A(5).get(), p.name, data.name, data.n.length, text, bytes.length);
console.log((await import("./lib/sum.ts")).sum(4, 5), import.meta.main, import.meta.url.includes("bundle.ts"));
namespace N { export const k = 9 } console.log(N.k);
