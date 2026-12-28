// bugs 35 and 36
const g = Symbol.toStringTag; class A { a = 1; } A.prototype[g] = "ProtoTag"; class G { get [g]() { return "Tag"; } } class H { [g] = "Own"; a = 1; } class J { get [g]() { throw 1; } } class K2 extends Map { get [g]() { return "KK"; } }
console.log({ get [g]() { return "Lit"; }, b: 1 }, { [g]: "Data" }, Object.create({ [g]: "Proto" }), Object.create({ get [g]() { return "ProtoG"; } }), Object.create(null, { [g]: { value: "Null" } }), new A(), new G(), new H(), new J(), new K2([[1, 2]]));
async function* ag() {} function* gg() {} const M = () => new Map([[1, 2], [{ a: 1 }, "x"]]), S = () => new Set([1, "b"]);
console.log(ag(), gg(), M().entries(), M().keys(), M().values(), S().values(), S().entries(), new Map().keys(), "ab"[Symbol.iterator](), [1].values(), "a".matchAll(/a/g), Iterator.from({ next() {} }), [1].values().map(x => x), ag.prototype, Iterator.prototype);
console.log({ a: ag(), b: M().values(), c: "x"[Symbol.iterator](), d: { e: { f: S().values() } } }, [M().values()]);
class P { [Symbol.iterator]() {} } class R extends P { a = 1; } class Z { get [Symbol("g")]() { return 1; } [Symbol("m")]() {} } class I2 extends Iterator { next() {} } console.log(new P(), new R(), new Z(), new I2(), { [Symbol.iterator]() {}, [Symbol("k")]: 1 });
