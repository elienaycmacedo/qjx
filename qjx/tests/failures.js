// Errors inside a Worker are shown, and the program goes on
import * as os from 'qjs:os';
const parent = os.Worker.parent;
if (parent) parent.onmessage = async ({ data: m }) => {
  parent.onmessage = null;
  if (m === 0) os.setTimeout(() => { throw new Error('in timer'); }, 5);
  if (m === 1) { Promise.reject(new Error('promise')); os.setTimeout(() => parent.postMessage('continues'), 20); }
  if (m === 2) throw new Error('async');
  if (m === 3) { const p = Promise.reject(new Error('handled')); await null; p.catch(() => parent.postMessage('handled')); }
};
else {
  for (let i = 0; i < 4; i++) { const w = new os.Worker('failures.js'); w.onmessage = e => print(e.data); w.postMessage(i); await os.sleepAsync(150); }
  for (const f of ['top.js', 'never.js']) { const w = new os.Worker('./lib/' + f); w.onmessage = e => print(e.data); await os.sleepAsync(150); }
  print('end');
}
