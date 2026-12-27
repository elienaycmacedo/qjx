print(typeof Intl, Temporal.PlainDate.from("2024-02-29").add({ years: 1 }).toString(), Temporal.Instant.from("2024-01-01T00:00Z").toZonedDateTimeISO("+05:30").toString());
print(new ShadowRealm().evaluate("typeof Temporal + typeof std"), Object.getOwnPropertyDescriptor(Error.prototype, "stack") !== undefined, Object.hasOwn(new Error("x"), "stack"));
"use strict"; print((function f(n) { "use strict"; return n ? f(n - 1) : "cauda"; })(1e6));
try { (function g() { return g() + 1; })(); } catch (e) { print(e.name); }
