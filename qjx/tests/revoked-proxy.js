// bugs 37 and 40
const rev = v => { const r = Proxy.revocable(v, {}); r.revoke(); return r.proxy; }, o = rev({}), f = rev(function () {}), a = rev([]);
console.log(o, f, a, { a: o, f }, [o]); console.log("%o %s", o, 1); console.dir(o); console.log(new Proxy(class Q {}, {}), new Proxy(function w() {}, {}));
class A { static name = "Other"; } class B { static name() {} } class C { static get name() { return "G"; } } class D { static name = 5; } class E1 { static name = ""; } class H extends A {} class T2 {} Object.defineProperty(T2, "name", { value: "Renamed" });
function F() {} Object.defineProperty(F, "name", { value: "FF" }); const an = class {}, anx = class extends A {}, arrow = () => 1;
console.log(new A(), new B(), new C(), new D(), new E1(), new F(), new H(), new T2(), new an(), new anx(), A, B, C, D, E1, F, H, T2, an, anx, arrow, class {}, () => 1, F.bind(null), (class Z {}).bind(null));
