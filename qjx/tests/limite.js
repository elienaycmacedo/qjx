import * as os from "qjs:os";
const w = new os.Worker("./lib/enche.js");
w.onmessage = e => { console.log(e.data.r); w.onmessage = null; };
