// std.exit in a Worker ends only that Worker, in the middle of whatever it is doing; the main program goes on and ends by itself
import * as os from 'qjs:os'; import * as std from 'qjs:std';
const parent = os.Worker.parent;
if (parent) parent.onmessage = async ({ data: m }) => {
  parent.postMessage("before " + m); os.setTimeout(() => parent.postMessage("NOT timer"), 5); Promise.resolve().then(() => parent.postMessage("NOT job"));
  if (m === 0) try { std.exit(3); } catch { parent.postMessage("NOT catch"); } finally { parent.postMessage("NOT finally"); }
  if (m === 1) { await 0; await 0; parent.postMessage("async"); std.exit(3); }
  if (m === 2) os.setTimeout(() => { Promise.reject(new Error("NOT")); std.exit(3); }, 1);
  if (m === 3) [1].forEach(() => std.exit(3));
  if (m !== 1 && m !== 2) parent.postMessage("NOT after");
};
else {
  globalThis.kept = [];
  for (let i = 0; i < 4; i++) { const w = new os.Worker("exit.js"); kept.push(w); w.onmessage = e => { if (!/^NOT job/.test(e.data) || i === 0 || i === 3) print(e.data); }; w.postMessage(i); await os.sleepAsync(120); }
  for (const f of ["./lib/exit1.js", "./lib/exit2.js"]) { const w = new os.Worker(f); kept.push(w); w.onmessage = e => print(e.data); await os.sleepAsync(120); }
  print("main alive");
}
