import * as os from 'qjs:os';
os.setTimeout(() => os.Worker.parent.postMessage('before stop'), 20);
await new Promise(() => {});
