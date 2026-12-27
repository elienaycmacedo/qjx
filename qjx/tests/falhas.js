// Erros dentro de um Worker aparecem, e o programa segue
import * as os from 'qjs:os';
const pai = os.Worker.parent;
if (pai) pai.onmessage = async ({ data: m }) => {
  pai.onmessage = null;
  if (m === 0) os.setTimeout(() => { throw new Error('no timer'); }, 5);
  if (m === 1) { Promise.reject(new Error('promise')); os.setTimeout(() => pai.postMessage('segue'), 20); }
  if (m === 2) throw new Error('async');
  if (m === 3) { const p = Promise.reject(new Error('tratada')); await null; p.catch(() => pai.postMessage('tratada')); }
};
else {
  for (let i = 0; i < 4; i++) { const w = new os.Worker('falhas.js'); w.onmessage = e => print(e.data); w.postMessage(i); await os.sleepAsync(150); }
  for (const f of ['topo.js', 'nunca.js']) { const w = new os.Worker('./lib/' + f); w.onmessage = e => print(e.data); await os.sleepAsync(150); }
  print('fim');
}
