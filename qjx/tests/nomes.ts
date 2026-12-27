enum E { ["c"] = 2, [`d`] = 3, ["e f"], g = E.c | 8 }
const enum S { ["a-b"] = "x" }
console.log(JSON.stringify(E), S["a-b"]);
abstract class A { abstract m(): void; }
console.log(typeof A);
try { (0, eval)("1"); abstract
class X {} } catch (e) { console.log(String(e)); }
