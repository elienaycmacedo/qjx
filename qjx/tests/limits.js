// Limites para nao travar a maquina. Vale para quem importa este arquivo e para todos os processos que ele criar:
// prioridade BelowNormal, 1 GB por processo, e tudo e encerrado junto com o runner. No maximo 3 processos por vez.
// Antes de cada processo olha a memoria fisica livre: abaixo de 1,5 GB roda um so por vez; abaixo de 768 MB espera ate 1 minuto
// antes de abrir esse um.
//   import { vaga } from "./limits.js"; await vaga(() => rodar(...));
//   bun --no-install limits.js programa [argumentos]     roda um programa com os mesmos limites (10 minutos no maximo)
let livre = () => Infinity;   // memoria fisica livre, em MB
if (process.platform === "win32") {
  const { dlopen, FFIType: F } = await import("bun:ffi");
  const k = dlopen("kernel32.dll", {
    GetCurrentProcess: { args: [], returns: F.ptr }, CreateJobObjectW: { args: [F.ptr, F.ptr], returns: F.ptr },
    SetInformationJobObject: { args: [F.ptr, F.i32, F.ptr, F.u32], returns: F.i32 }, AssignProcessToJobObject: { args: [F.ptr, F.ptr], returns: F.i32 },
    GlobalMemoryStatusEx: { args: [F.ptr], returns: F.i32 },
  }).symbols;
  const mem = Buffer.alloc(64); mem.writeUInt32LE(64, 0);
  livre = () => k.GlobalMemoryStatusEx(mem) ? Number(mem.readBigUInt64LE(16) >> 20n) : 0;
  const job = k.CreateJobObjectW(null, null), info = Buffer.alloc(144);   // JOBOBJECT_EXTENDED_LIMIT_INFORMATION
  info.writeUInt32LE(0x2000 | 0x100 | 0x20, 16);   // KILL_ON_JOB_CLOSE, PROCESS_MEMORY, PRIORITY_CLASS
  info.writeUInt32LE(0x4000, 56);                  // BELOW_NORMAL_PRIORITY_CLASS
  info.writeBigUInt64LE(1n << 30n, 112);
  if (!job || !k.SetInformationJobObject(job, 9, info, info.length) || !k.AssignProcessToJobObject(job, k.GetCurrentProcess())) { console.error("limits.js: nao foi possivel limitar os processos"); process.exit(2); }
}
let ativos = 0, vez = Promise.resolve(), avisou = false, saiu = () => {};
async function entrar() {   // um por vez, na ordem de chegada
  for (let t0 = Date.now(); ; await (ativos ? new Promise(r => { saiu = r; }) : Bun.sleep(200))) {   // com algum rodando, confere de novo assim que ele sai
    if (ativos >= 3) { t0 = Date.now(); continue; }
    const mb = livre(); if (mb >= 1536 || !ativos && mb >= 768) break;
    if (!avisou) { avisou = true; console.error("limits.js: pouca memoria livre (" + livre() + " MB); um processo por vez"); }
    if (ativos) t0 = Date.now(); else if (Date.now() - t0 > 60000) break;
  }
  ativos++;
}
export async function vaga(f) {
  const minha = vez = vez.then(entrar); await minha;
  try { return await f(); } finally { ativos--; saiu(); }
}
if (import.meta.main) process.exit(await vaga(() => Bun.spawn(process.argv.slice(2), { stdin: "inherit", stdout: "inherit", stderr: "inherit", timeout: 600000 }).exited));
