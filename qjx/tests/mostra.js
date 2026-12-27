// console, como no Bun
class P { x = 1; #y = 2; get z() { return 3; } } const c = { a: 1 }; c.c = c;
console.log({ a: 1, b: [1, "x", { c: null }], "k-1": undefined, f() {}, [Symbol("s")]: 1n }, new Map([["k", { z: 1 }]]), new Set([1, "a"]), [undefined, -0, 1n], new P(), class A {}, c, Object.create(null), new Date(0), /x/g, new Uint8Array(3), new Proxy({ p: 1 }, {}), Promise.resolve(1), [1, , 3]);
console.log("%s %d %o %% %j", "s", "2", { a: 1 }, [1]); console.info("i"); console.debug("d"); console.table([{ a: 1, b: 2 }, { a: 3 }]); console.group("g"); console.log("dentro\n", { a: { b: { c: { d: 1 } } } }); console.groupEnd(); console.count(); console.count("x"); console.countReset(); console.count(); console.log(); console.log({ [Symbol.for("nodejs.util.inspect.custom")]: () => "meu" });
console.log(new (class E2 extends Error { cod = 1; })("m").message, Object.keys(console).length > 10, typeof console.log.name);
