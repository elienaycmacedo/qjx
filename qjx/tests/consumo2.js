const i = new Map([[1, 2]]).entries(), s = new Set(["a"]).values();
console.log(i, i); console.log([s, s]); console.log({ s }, "%o", s); console.log("%o %O", i, i); console.table(s); console.table(s);
console.log([...i], [...s], i, s);
