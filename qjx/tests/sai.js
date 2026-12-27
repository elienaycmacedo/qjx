// std.exit no Worker encerra so ele, no meio do que estiver fazendo; o principal segue e termina sozinho
import * as os from 'qjs:os'; import * as std from 'qjs:std';
const pai = os.Worker.parent;
if (pai) pai.onmessage = async ({ data: m }) => {
  pai.postMessage("antes " + m); os.setTimeout(() => pai.postMessage("NAO timer"), 5); Promise.resolve().then(() => pai.postMessage("NAO job"));
  if (m === 0) try { std.exit(3); } catch { pai.postMessage("NAO catch"); } finally { pai.postMessage("NAO finally"); }
  if (m === 1) { await 0; await 0; pai.postMessage("async"); std.exit(3); }
  if (m === 2) os.setTimeout(() => { Promise.reject(new Error("NAO")); std.exit(3); }, 1);
  if (m === 3) [1].forEach(() => std.exit(3));
  if (m !== 1 && m !== 2) pai.postMessage("NAO depois");
};
else {
  globalThis.guardados = [];
  for (let i = 0; i < 4; i++) { const w = new os.Worker("sai.js"); guardados.push(w); w.onmessage = e => { if (!/^NAO job/.test(e.data) || i === 0 || i === 3) print(e.data); }; w.postMessage(i); await os.sleepAsync(120); }
  for (const f of ["./lib/sai1.js", "./lib/sai2.js"]) { const w = new os.Worker(f); guardados.push(w); w.onmessage = e => print(e.data); await os.sleepAsync(120); }
  print("principal vivo");
}
