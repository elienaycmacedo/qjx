import { soma, Cor, type Nada } from "./lib/soma.ts";
import dados from "./lib/dados.json" with { type: "json" };
import texto from "./lib/texto.txt" with { type: "text" };
import bytes from "./lib/bytes.bin" with { type: "bytes" };
interface P { nome: string }
class A<T> { constructor(private readonly v: T) {} get(): T { return this.v; } }
const p = { nome: "z" } satisfies P;
console.log(soma(1, 2), Cor.Verde, Cor[3], new A(5).get(), p.nome, dados.nome, dados.n.length, texto, bytes.length);
console.log((await import("./lib/soma.ts")).soma(4, 5), import.meta.main, import.meta.url.includes("pacote.ts"));
namespace N { export const k = 9 } console.log(N.k);
