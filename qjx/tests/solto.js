// Worker que ninguem guarda: as mensagens chegam, e o programa termina quando ele nao tem mais o que mandar
import * as os from 'qjs:os';
const pai = os.Worker.parent, eu = 'solto.js', modo = m => { const w = new os.Worker(eu); w.onmessage = e => print(m, e.data); w.postMessage(m); return w; };
if (pai) pai.onmessage = ({ data: m }) => {
  if (m === 'eco') pai.onmessage = e => pai.postMessage('eco ' + e.data);
  if (m === 'fim') { pai.onmessage = null; for (let i = 0; i < 3; i++) pai.postMessage(i); }
  if (m === 'tarde') { pai.onmessage = null; os.setTimeout(() => pai.postMessage('so depois'), 150); }
  if (m === 'erro') { pai.postMessage('antes'); pai.onmessage = null; }
};
else {
  modo('fim'); await os.sleepAsync(400);
  modo('tarde'); await os.sleepAsync(500);
  { const w = modo('eco'); w.postMessage('um'); os.setTimeout(() => w.postMessage('dois'), 60); }
  await os.sleepAsync(400);
  { const w = new os.Worker(eu), a = new ArrayBuffer(8), b = new ArrayBuffer(4), u = new Uint8Array(a); u[0] = 7;
    const r = f => { try { return f(); } catch (e) { return e.name; } };
    w.onmessage = e => { print('volta', e.data.slice(4)); w.onmessage = null; };
    w.postMessage('eco'); print(r(() => w.postMessage(1, [a, a])), r(() => w.postMessage(1, [{}])), r(() => w.postMessage(1, 5)), r(() => w.postMessage(() => 1, [a])), a.byteLength);
    w.postMessage(String(u[0]), [a]); print(a.byteLength, u.length, a.detached, r(() => w.postMessage(1, [a]))); w.postMessage('x', { transfer: [b] }); print(b.byteLength, r(() => w.postMessage('y', undefined))); }
}
