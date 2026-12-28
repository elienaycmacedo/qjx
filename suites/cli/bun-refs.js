// The reference output of the files in bun-files.js, made by Bun itself. Not needed to run the tests.
//   bun --no-install suites/cli/bun-refs.js           writes bun/<file>.txt again with the Bun that runs it
//   bun --no-install suites/cli/bun-refs.js --check   only compares that Bun's output with bun/, and says which files differ
// The references were made with Bun 1.5.0, the version that QuickJX follows.
import { BUN } from "./bun-files.js";
import { join, sep } from "node:path";

const here = import.meta.dir, check = process.argv.includes("--check");
let differ = 0;
for (const f of BUN) {
  const p = Bun.spawn([process.execPath, "--no-install", f], { cwd: here, stdin: "ignore", stdout: "pipe", stderr: "pipe" });
  const out = (await new Response(p.stdout).text()).replaceAll("\r\n", "\n").replaceAll(here + sep, "");
  await p.exited;
  const ref = join(here, "bun", f + ".txt");
  if (!check) await Bun.write(ref, out);
  else if (out !== await Bun.file(ref).text()) { differ++; console.log(`differs: ${f}`); }
}
console.log(check ? `${BUN.length - differ} of ${BUN.length} as in bun/ (Bun ${Bun.version})` : `wrote ${BUN.length} files in bun/ (Bun ${Bun.version})`);
process.exit(differ ? 1 : 0);
