import * as os from "qjs:os";
const a = new Int32Array(new SharedArrayBuffer(8)), t = Date.now();
const r = await Atomics.waitAsync(a, 0, 0, 40).value; print(r, Date.now() - t >= 38);
const q = Atomics.waitAsync(a, 0, 0).value; os.setTimeout(() => Atomics.notify(a, 0), 20); print(await q);
Atomics.waitAsync(a, 0, 0).value.then(() => print("nunca")); print(Atomics.wait(a, 0, 0, 10));
