// Limits so the machine does not lock up. They apply to whoever imports this file and to every process it creates:
// BelowNormal priority, 1 GB per process, and everything is ended together with the runner. At most 3 processes at a time.
// Before each process it looks at the free physical memory: below 1.5 GB it runs one at a time; below 768 MB it waits up to 1 minute
// before starting that one.
//   import { slot } from "./limits.js"; await slot(() => run(...));
//   bun --no-install limits.js program [arguments]     runs a program with the same limits (10 minutes at most)
let free = () => Infinity;   // free physical memory, in MB
if (process.platform === "win32") {
  const { dlopen, FFIType: F } = await import("bun:ffi");
  const k = dlopen("kernel32.dll", {
    GetCurrentProcess: { args: [], returns: F.ptr }, CreateJobObjectW: { args: [F.ptr, F.ptr], returns: F.ptr },
    SetInformationJobObject: { args: [F.ptr, F.i32, F.ptr, F.u32], returns: F.i32 }, AssignProcessToJobObject: { args: [F.ptr, F.ptr], returns: F.i32 },
    GlobalMemoryStatusEx: { args: [F.ptr], returns: F.i32 },
  }).symbols;
  const mem = Buffer.alloc(64); mem.writeUInt32LE(64, 0);
  free = () => k.GlobalMemoryStatusEx(mem) ? Number(mem.readBigUInt64LE(16) >> 20n) : 0;
  const job = k.CreateJobObjectW(null, null), info = Buffer.alloc(144);   // JOBOBJECT_EXTENDED_LIMIT_INFORMATION
  info.writeUInt32LE(0x2000 | 0x100 | 0x20, 16);   // KILL_ON_JOB_CLOSE, PROCESS_MEMORY, PRIORITY_CLASS
  info.writeUInt32LE(0x4000, 56);                  // BELOW_NORMAL_PRIORITY_CLASS
  info.writeBigUInt64LE(1n << 30n, 112);
  if (!job || !k.SetInformationJobObject(job, 9, info, info.length) || !k.AssignProcessToJobObject(job, k.GetCurrentProcess())) { console.error("limits.js: could not limit the processes"); process.exit(2); }
}
let active = 0, turn = Promise.resolve(), warned = false, left = () => {};
async function enter() {   // one at a time, in order of arrival
  for (let t0 = Date.now(); ; await (active ? new Promise(r => { left = r; }) : Bun.sleep(200))) {   // with one running, checks again as soon as it ends
    if (active >= 3) { t0 = Date.now(); continue; }
    const mb = free(); if (mb >= 1536 || !active && mb >= 768) break;
    if (!warned) { warned = true; console.error("limits.js: little free memory (" + free() + " MB); one process at a time"); }
    if (active) t0 = Date.now(); else if (Date.now() - t0 > 60000) break;
  }
  active++;
}
export async function slot(f) {
  const mine = turn = turn.then(enter); await mine;
  try { return await f(); } finally { active--; left(); }
}
if (import.meta.main) process.exit(await slot(() => Bun.spawn(process.argv.slice(2), { stdin: "inherit", stdout: "inherit", stderr: "inherit", timeout: 600000 }).exited));
