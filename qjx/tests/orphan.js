// A Worker that nobody keeps: its messages arrive, and the program ends when it has nothing more to send
import * as os from 'qjs:os';
const parent = os.Worker.parent, script = 'orphan.js', mode = m => { const w = new os.Worker(script); w.onmessage = e => print(m, e.data); w.postMessage(m); return w; };
if (parent) parent.onmessage = ({ data: m }) => {
  if (m === 'echo') parent.onmessage = e => parent.postMessage('echo ' + e.data);
  if (m === 'end') { parent.onmessage = null; for (let i = 0; i < 3; i++) parent.postMessage(i); }
  if (m === 'late') { parent.onmessage = null; os.setTimeout(() => parent.postMessage('only later'), 150); }
  if (m === 'error') { parent.postMessage('before'); parent.onmessage = null; }
};
else {
  mode('end'); await os.sleepAsync(400);
  mode('late'); await os.sleepAsync(500);
  { const w = mode('echo'); w.postMessage('one'); os.setTimeout(() => w.postMessage('two'), 60); }
  await os.sleepAsync(400);
  { const w = new os.Worker(script), a = new ArrayBuffer(8), b = new ArrayBuffer(4), u = new Uint8Array(a); u[0] = 7;
    const r = f => { try { return f(); } catch (e) { return e.name; } };
    w.onmessage = e => { print('back', e.data.slice(5)); w.onmessage = null; };
    w.postMessage('echo'); print(r(() => w.postMessage(1, [a, a])), r(() => w.postMessage(1, [{}])), r(() => w.postMessage(1, 5)), r(() => w.postMessage(() => 1, [a])), a.byteLength);
    w.postMessage(String(u[0]), [a]); print(a.byteLength, u.length, a.detached, r(() => w.postMessage(1, [a]))); w.postMessage('x', { transfer: [b] }); print(b.byteLength, r(() => w.postMessage('y', undefined))); }
}
