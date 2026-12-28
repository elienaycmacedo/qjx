// The main file is CommonJS: it uses require and module
const e = require("./e.mjs"), b = require("./b.cjs");
console.log(e.x, b.k, typeof require.cache, require.main === module, this === module.exports);
try { require("./missing"); } catch (err) { console.log(err.code, err.message.startsWith("Cannot find module")); }
module.exports = 5;
