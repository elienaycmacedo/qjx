import * as os from 'qjs:os';
os.setTimeout(() => os.Worker.parent.postMessage('depois do topo'), 20);
await Promise.reject(new Error('no topo'));
