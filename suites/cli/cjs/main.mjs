// ES and CommonJS modules that load each other, and JSON
import "./a.mjs";
import b, { k } from "./b.cjs";
import * as ns from "./b.cjs";
import d, * as es from "./es.cjs";
console.log("main", k, Object.keys(ns).join(","), b.k, d, es.n);
const e = require("./e.mjs");
console.log(e.x, e.default, require("./data.json").list.length, require("./b.cjs") === b);
