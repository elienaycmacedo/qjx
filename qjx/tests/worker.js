import * as os from "qjs:os";
const w = new os.Worker("./lib/worker.ts"); w.onmessage = e => { print("dobro", e.data.dobro); w.onmessage = null; }; w.postMessage({ n: 21 });
