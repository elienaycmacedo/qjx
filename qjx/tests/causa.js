function f() { throw new RangeError("fim", { cause: new Error("causa") }); }
console.log(Object.getOwnPropertyDescriptor(new Error("x"), "stack").enumerable, "stack" in Error.prototype);
f();
