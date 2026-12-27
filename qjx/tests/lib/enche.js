import * as os from "qjs:os";
const p = os.Worker.parent;
let a = [], r; try { for (;;) a.push(new Array(1000).fill(1)); } catch (e) { r = e?.name + " " + e?.message; }
a = null;
p.postMessage({ r }); p.onmessage = null;
