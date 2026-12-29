// CommonJS, imported by main.mjs: it runs while the graph loads, as in Bun
console.log("b.cjs", typeof module, __filename.endsWith("b.cjs"));
exports.k = 1;
exports.later = () => 2;
