import * as std from 'qjs:std';
import * as os from 'qjs:os';
const r = f => { try { const v = f(); return typeof v === "number" ? v < 0 : v; } catch (e) { return e.name; } }, b = new ArrayBuffer(8), fd = os.open(scriptArgs[0], os.O_RDONLY);
print(os.close(fd), [fd, 9999, -1].map(n => [os.close(n) < 0, r(() => os.read(n, b, 0, 8)), r(() => os.write(n, b, 0, 8)), r(() => os.seek(n, 0, 0)), std.fdopen(n, "r"), os.isatty(n), r(() => os.setReadHandler(n, () => {})), r(() => os.setWriteHandler(n, () => {}))].join()).join(" "));
const p = std.popen("echo one&& " + (os.platform === "win32" ? "ping -n 2 127.0.0.1 >nul" : "sleep 1") + "&& echo two", "r"), rd = p.fileno(), file = os.open(scriptArgs[0], os.O_RDONLY); let n = 0;
os.setWriteHandler(1, () => { os.setWriteHandler(1, null); print("output"); });
os.setReadHandler(file, () => { os.setReadHandler(file, null); print("file", os.read(file, b, 0, 6), os.close(file)); });
os.setReadHandler(rd, () => { const q = os.read(rd, b, 0, 8); if (!q) { os.setReadHandler(rd, null); print("end", p.close()); } else print("pipe", String.fromCharCode(...new Uint8Array(b, 0, q)).trim()); });
let t = 0; os.setTimeout(() => { t = 1; print("timer"); }, 300);
