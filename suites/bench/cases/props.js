// Property access: what inline caches would speed up. Each benchmark does 1000 accesses a call.
const N = 1000;
class Point { constructor(x, y) { this.x = x; this.y = y; } get len() { return this.x + this.y; } sum() { return this.x + this.y; } }
const one = new Point(1, 2);
// four and sixteen object shapes at the same place in the code
const four = [{ x: 1, y: 2 }, { y: 2, x: 1 }, { x: 1, y: 2, z: 3 }, { w: 0, x: 1, y: 2 }];
const sixteen = []; for (let i = 0; i < 16; i++) { const o = {}; o["k" + i] = i; o.x = 1; o.y = 2; sixteen.push(o); }
const deep = Object.create(Object.create(Object.create({ x: 1 })));

bench("props: read, one shape", () => { let s = 0; for (let i = 0; i < N; i++) s += one.x; return s; });
bench("props: write, one shape", () => { for (let i = 0; i < N; i++) one.y = i; });
bench("props: read, four shapes", () => { let s = 0; for (let i = 0; i < N; i++) s += four[i & 3].x; return s; });
bench("props: read, sixteen shapes", () => { let s = 0; for (let i = 0; i < N; i++) s += sixteen[i & 15].x; return s; });
bench("props: read through the prototype chain", () => { let s = 0; for (let i = 0; i < N; i++) s += deep.x; return s; });
bench("props: method call", () => { let s = 0; for (let i = 0; i < N; i++) s += one.sum(); return s; });
bench("props: getter", () => { let s = 0; for (let i = 0; i < N; i++) s += one.len; return s; });
bench("props: computed key", () => { const k = ["x", "y"]; let s = 0; for (let i = 0; i < N; i++) s += one[k[i & 1]]; return s; });
bench("props: new object, same shape", () => { let o; for (let i = 0; i < N; i++) o = new Point(i, i); return o; });
bench("props: object literal", () => { let o; for (let i = 0; i < N; i++) o = { a: i, b: i, c: i }; return o; });
bench("props: global variable", () => { let s = 0; for (let i = 0; i < N; i++) s += globalThis.N1; return s; });
globalThis.N1 = 1;
