import * as os from 'qjs:os';
os.setTimeout(() => os.Worker.parent.postMessage('antes de parar'), 20);
await new Promise(() => {});
