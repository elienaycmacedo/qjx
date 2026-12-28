// the order of addInitializer, constructor properties and fields (bug 95)
let log: any[] = []; const S = (t: any) => `${"x" in t}/${t?.x}/${t?.f}/${t?.y}`;
const d = (n: string, r?: any) => (v: any, c: any) => { c.addInitializer(function (this: any) { log.push(n + ":" + (c.static ? "st" : S(this))) }); return r?.(v, c) };
const show = (n: string, f: any) => { log = []; try { f() } catch (e: any) { log.push("! " + e.name) } console.log(n, log.join("  ")) }; const L = (n: string, t: any, v?: any) => { log.push(n + ":" + S(t)); return v };
show("all", () => { class A { @d("m") m() { } @d("g") get g() { return 1 } @d("s") set s(v) { } @d("f") f = L("fi", this, 2); @d("ac") accessor a = L("ai", this, 3); h = L("hi", this, 4); @d("f2") f2 = L("f2i", this, 5); constructor(public x = 7, private y = 8) { L("ctor", this) } } new A });
show("no field", () => { class A { @d("m") m() { } constructor(public x = 7) { L("ctor", this) } } new A });
show("field only", () => { class A { @d("f") f = L("fi", this, 2); constructor(public x = 7) { L("ctor", this) } } new A });
show("accessor only", () => { class A { @d("a") accessor f = L("ai", this, 2); constructor(public x = 7) { L("ctor", this) } } new A });
show("no prop", () => { class A { @d("m") m() { } @d("f") f = L("fi", this, 2); constructor() { L("ctor", this) } } new A });
show("no ctor", () => { class A { @d("m") m() { } @d("f") f = L("fi", this, 2) } new A });
class B0 { b = 1; constructor() { L("base", this) } }
show("deriv", () => { class A extends B0 { @d("m") m() { } @d("f") f = L("fi", this, 2); h = L("hi", this); constructor(public x = 7) { super(); L("ctor", this) } } new A });
show("deriv spread", () => { class A extends B0 { @d("m") m() { } @d("f") f = L("fi", this, 2); constructor(public x = 7) { super(...([] as [])); L("ctor", this) } } new A });
show("deriv before", () => { class A extends B0 { @d("m") m() { } f = L("fi", this, 2); constructor(public x = 7) { L("pre", {}); super(); L("ctor", this) } } new A });
show("deriv arrow", () => { class A extends B0 { @d("m") m() { } f = L("fi", this, 2); constructor(public x = 7) { const s = () => super(); s(); L("ctor", this) } } new A });
show("deriv no ctor", () => { class A extends B0 { @d("m") m() { } @d("f") f = L("fi", this, 2) } new A });
show("deriv 2", () => { class A { @d("m") m() { } constructor(public x = 7) { L("ca", this) } } class B extends A { @d("n") n() { } constructor(public y = 9) { super(1); L("cb", this) } } new B });
show("private", () => { class A { @d("p") #p() { return 1 } @d("pf") #q = 1; @d("m") m() { return this.#p() + this.#q } constructor(public x = 7) { log.push(this.m()) } } new A });
show("private use", () => { const u = (n: string) => (v: any, c: any) => { c.addInitializer(function (this: any) { log.push(n + c.access.has(this)) }) }; class A { @u("p") #p() { return 1 } @u("q") #q = 1; @u("m") m() { return this.#p() + this.#q } constructor(public x = 7) { } } new A });
show("private field seen", () => { class A { #z = 5; @((v: any, c: any) => { c.addInitializer(function (this: any) { try { log.push(this.see()) } catch (e: any) { log.push(e.name) } }) }) see() { return this.#z } #w() { return 1 } @((v: any, c: any) => { c.addInitializer(function (this: any) { try { log.push(this.see2()) } catch (e: any) { log.push(e.name) } }) }) see2() { return this.#w() } constructor(public x = 7) { } } new A });
show("static", () => { class A { @d("sm") static m() { } @d("m") m() { } @d("sf") static f = 1; constructor(public x = 7) { } } new A });
show("throws", () => { class A { @((v: any, c: any) => { c.addInitializer(() => { throw new RangeError }) }) m() { } f = L("fi", this); constructor(public x = L("arg", {}, 1)) { L("ctor", this) } } new A });
show("readonly", () => { class A { @d("m") m() { } @d("f") f = this.x * 2; constructor(readonly x = 7, z = 1, protected override y = 3) { log.push(this.f, z) } } new A });
show("keys", () => { class A { @d("m") m() { } c = 1; @d("f") f = 2; constructor(public x = 7, public y = 8) { } } log.push(Object.keys(new A).join()) });
show("keys2", () => { class A { c = 1; f = 2; constructor(public x = 7, public y = 8) { } } log.push(Object.keys(new A).join()) });
show("bind", () => { const bound = (v: any, c: any) => { c.addInitializer(function (this: any) { this[c.name] = this[c.name].bind(this) }) }; class A { @bound m() { return this.x } k = 1; constructor(public x = 7) { } } const a = new A, { m } = a; log.push(m(), Object.keys(a).join()) });
show("args", () => { class A { @d("m") m() { } constructor(public x: number, y = this instanceof A && L("ay", this, 1)) { L("ctor", this) } } new A(5) });
