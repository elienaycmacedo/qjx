class A { x = 1; y = this.q; constructor(readonly q: number, private p = 2) { this.x++; } }
class B { a: number; tag = "B"; constructor(a: number) { this.a = a; } }
class D extends B { x = this.a + 1; y = 2; constructor(private b: number, public c = 3) { super(b); this.x++; } }
class E extends B { z = 1; constructor(public w: number) { const f = () => super(w); f(); } }
class F { #h = 5; k = this.#h; constructor(public a: number, { b } = { b: 1 }, public c = b) {} }
console.log(JSON.stringify([new A(7), new D(5), new E(3), new F(1)]));
class G { n = () => this.v; constructor(public v: number) {} }
console.log(new G(4).n(), Object.keys(new G(4)).join());
