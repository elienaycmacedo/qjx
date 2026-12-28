import * as os from 'qjs:os';
os.setTimeout(() => os.Worker.parent.postMessage('after top'), 20);
await Promise.reject(new Error('at top'));
