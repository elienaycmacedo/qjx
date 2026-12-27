console.log({ f() {} }, { f: () => {} }, { f: function () {} }, { f: function g() {} }, { async f() {} }, { *f() {} }, { "a b"() {} }, { ["z" + 1]() {} }, { ["y" + 1]: () => {} }, { [Symbol("s")]() {} });
const o = {}; o.h = () => {}; let k = () => {}, j = function () {}; console.log(o, k, j, [() => {}], class { static m() {} }.m, new (class { q = () => {} })());
console.log((class { m() {} }).prototype.m, Object.getOwnPropertyDescriptor({ get x() { return 1 } }, "x").get);
console.log({ 1() {} }, { 2: () => {} }, { set x(v) {} }, class { static { this.z = () => {} } }.z);
let { dd = () => {} } = {}, [ee = function () {}] = []; let ff; ff = () => {}; ff ??= 1; console.log(dd, ee, ff); const pp = (gg = () => {}) => gg; console.log(pp());
