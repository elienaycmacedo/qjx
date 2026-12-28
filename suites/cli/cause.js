function f() { throw new RangeError("end", { cause: new Error("cause") }); }
console.log(Object.getOwnPropertyDescriptor(new Error("x"), "stack").enumerable, "stack" in Error.prototype);
f();
