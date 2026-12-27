import * as os from "qjs:os";
const pai: any = (os.Worker as any).parent;
pai.onmessage = (e: { data: { n: number } }) => { pai.postMessage({ dobro: e.data.n * 2 }); pai.onmessage = null; };
