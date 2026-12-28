import * as std from 'qjs:std'; import * as os from 'qjs:os';
const f = scriptArgs[1], read = () => { const h = std.open(f, "rb"), b = new Uint8Array(64), n = h.read(b.buffer, 0, 64); h.close(); return [...b.subarray(0, n)].join(); };
const b = new Uint8Array([9, 8, 7, 6]);
for (const v of [b, b.subarray(1, 3), new DataView(b.buffer, 1, 2), new Uint16Array([1, 0x0203, 4]).subarray(1, 2), b.buffer, b.subarray(4), "", "é", { buffer: b.buffer }]) { std.writeFile(f, v); print(read()); }
try { std.writeFile(f, { buffer: b.buffer, byteOffset: 3, byteLength: 9 }); } catch (e) { print(e.name); }
os.remove(f);
