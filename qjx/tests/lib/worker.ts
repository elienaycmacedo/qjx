import * as os from "qjs:os";
const parent: any = (os.Worker as any).parent;
parent.onmessage = (e: { data: { n: number } }) => { parent.postMessage({ double: e.data.n * 2 }); parent.onmessage = null; };
