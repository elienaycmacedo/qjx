// Testes do qjx (com Intl) e do qjs (sem Intl): bun --no-install qjx/tests/run.js [qjx|qjs] [pasta dos executaveis]. A referencia e o Bun 1.5.0.
import { vaga } from "./limits.js";
import { existsSync, mkdirSync, rmSync, statSync } from "node:fs";
import { join, resolve } from "node:path";
const aqui = import.meta.dir, BIN = resolve(process.argv[3] ?? join(aqui, "../../zig-out/bin")), EXE = process.platform === "win32" ? ".exe" : "", tmp = join(aqui, ".tmp"); mkdirSync(tmp, { recursive: true });
const so = process.argv[2]; let ruins = 0, n = 0; const fila = [];
async function roda(exe, args, entrada) {
  const p = Bun.spawn([exe, ...args], { cwd: aqui, stdin: entrada === undefined ? "ignore" : new Blob([entrada]), stdout: "pipe", stderr: "pipe" }), t = setTimeout(() => p.kill(), 20000);
  const [o, e, c] = await Promise.all([new Response(p.stdout).text(), new Response(p.stderr).text(), p.exited]); clearTimeout(t); return { o: o.replaceAll("\r\n", "\n"), e: e.replaceAll("\r\n", "\n"), c };
}
const caso = (nome, exe, args, espera, { cod = 0, erro, entrada } = {}) => fila.push(vaga(async () => {
  const r = await roda(exe, args, entrada); n++;
  if (r.o === espera && r.c === cod && (erro ? erro.test(r.e) : !r.e)) return;
  ruins++; console.log(`FALHOU ${nome}\n  codigo ${r.c}\n  saida ${JSON.stringify(r.o)}\n  espera ${JSON.stringify(espera)}\n  erro ${r.e.slice(0, 400)}`);
}));
const BUN = ["timers.js", "espalha.js", "copia-getter.js", "ordem.ts", "lacoa.mjs", "mostra.js", "jsclassico.js", "imediato.js", "imediato2.js", "imediato3.js", "pilha.mjs", "dir.js", "trace.js", "cancelado.js", "proxyrevogado.js", "rotulos.js", "using.js", "iteradores.js", "console.js", "imediato4.js", "etiqueta.js", "numero.js", "consumo.js", "tabela.js", "coluna.js", "maiuscula.MJS", "nomes.js", "padrao.js", "chamada.js", "meta ç #1%.mjs", "jsxpos.jsx"], doBun = {}; for (const f of BUN) doBun[f] = (await roda(process.execPath, ["--no-install", f])).o.replaceAll(import.meta.dir + "\\", "");
const CLONA = `DataCloneError DataCloneError DataCloneError DataCloneError DataCloneError RangeError\n` + [["base", "Error", "e"], ["type", "TypeError", "t"], ["agg", "Error", "a"], ["sub", "Error", "s"], ["semmsg", "Error"], ["vazio", "RangeError"], ["objmsg", "Error", "conv"], ["getmsg", "Error"], ["nulo", "Error", "p"], ["nm", "SyntaxError", "nm"]].map(([k, t, m]) => { const s = `${t} ${t} ${m ?? ""} ${m === undefined ? "stack" : "message,stack"} string true undefined undefined`; return `${k} ${s} | ${s}\n`; }).join("") + "mesmo true true\n";
const CONSUMO2 = "MapIterator { \n  [ 1, 2 ],\n} MapIterator { \n  [ 1, 2 ],\n}\n[\n  SetIterator { \n    \"a\",\n  }, SetIterator { \n    \"a\",\n  }\n]\n{\n  s: SetIterator { \n    \"a\",\n  },\n} SetIterator { \n  \"a\",\n}\nMapIterator { \n  [ 1, 2 ],\n} MapIterator { \n  [ 1, 2 ],\n}\n┌───┬────────┐\n│   │ Values │\n├───┼────────┤\n│ 0 │ a      │\n└───┴────────┘\n┌───┬────────┐\n│   │ Values │\n├───┼────────┤\n│ 0 │ a      │\n└───┴────────┘\n[\n  [ 1, 2 ]\n] [ \"a\" ] MapIterator { } SetIterator { }\n";
const TS = "3 4 Azul 5 z ação 2 olá 4\n9 true true\n9\n", JSX = '"x" k 3 1 true\n';
for (const v of ["qjx", "qjs"]) {
  if (so && so !== v) continue;
  const q = join(BIN, v + EXE), mini = v === "qjs", c = (nome, args, espera, o) => caso(`${v} ${nome}`, q, args, espera, o);
  c("ts", ["ts.ts"], TS); c("ts com barra invertida", [join(aqui, "ts.ts")], TS); c("tsx", ["jsx.tsx"], JSX); c("jsx classico", ["classico.jsx"], "<a href><b>oi</b></a>\n");
  const d = join(tmp, v + " ç"); mkdirSync(d, { recursive: true });
  c("std", ["std.js", d.replaceAll("\\", "/")], 'linha 1 linha 2 null\n18 18 true\n0 null\n00042 x 1.50 undefined string\n{"a":[1,"é",null]}\nundefined undefined undefined undefined object quickjs-ng\npopen\ns m t1 t2\n');
  c("limite no worker", ["--memory-limit", "32000", "limite.js"], "InternalError out of memory\n");
  c("caminho longo", ["longo.js", join(tmp, v + "-longo").replaceAll("\\", "/"), q], "true 7 7 21 0 m.js,s.js\n0 0 0 2\n".repeat(2) + "0000000\n");
  c("texto longo", ["-e", "try { 'x'.repeat(2 ** 30) } catch (e) { print(e.name, e.message) }"], "RangeError Out of memory\n");
  c("byte nulo no caminho", ["nulo.mjs"], ".".repeat(27) + "\nReferenceError\nReferenceError\nReferenceError\n" + JSON.stringify(["[a\0b]", "[   a\0b]", "[a\0b   ]", "[a\0b   ]", "[a\0]", "[   a\0]"]) + "\n"); c("sem extensao", ["semext"], "ok 42 1\n"); c("extensao desconhecida", ["tipo.foo"], "ok 42 1\n");
  c("import com nome repetido", ["nome-repetido.mjs"], "", { cod: 1, erro: /SyntaxError: "x" has already been declared/ });
  c("bjson estragado", ["-m", "bjson-estragado.js"], "true true\nTypeError\nTypeError\n");
  c("erro de expressao regular", ["-e", "try { eval('1;\\n /[z-a]/') } catch (e) { print(e.name, /<input>:2:2/.test(e.stack)) }"], "SyntaxError true\n");
  c("worker em ts", ["worker.js"], "dobro 42\n"); c("waitAsync", ["espera.js"], "timed-out true\nok\ntimed-out\n");
  c("linguagem", ["linguagem.js"], `${mini ? "undefined" : "object"} 2025-02-28 2024-01-01T05:30:00+05:30[+05:30]\nobjectundefined false true\ncauda\nRangeError\n`);
  if (!mini) c("intl", ["intl.js"], "R$ 1.234,50 janeiro\n-04:00 M05L aäz\n");
  if (!mini) c("fuso", ["fuso.mjs"], "Asia/Tokyo 21 -540 Asia/Tokyo Asia/Tokyo\nNada/Nada 21 -540 Asia/Tokyo Asia/Tokyo\namerica/new_york 21 -540 Asia/Tokyo Asia/Tokyo\nGMT+3 12 0 UTC UTC\nEurope/Paris 14 -60 Europe/Paris Europe/Paris\n");
  c("tla sem fim", ["tla.mjs"], "antes\n", { cod: 1, erro: /never settled/ }); c("erro", ["erro.js"], "", { cod: 1, erro: /TypeError.*\n.*erro\.js:1/ }); c("sintaxe", ["sintaxe.ts"], "", { cod: 1, erro: /SyntaxError.*\n.*sintaxe\.ts:1/ }); c("modulo que lanca", ["lanca.mjs"], "", { cod: 1, erro: /RangeError: fim\n.*lanca\.mjs:2/ });
  c("-e", ["-e", "print(6*7, 'é')"], "42 é\n"); c("-e --ts", ["--ts", "-e", "let a: number = 1; print(a)"], "1\n"); c("-e modulo", ["-e", "import * as o from 'qjs:os'; print(typeof o.now)"], "function\n"); c("stdin", ["-"], "oi\n", { entrada: "print('oi')" });
  c("--std", ["--std", "-e", "print(typeof std.open, typeof os.open, typeof bjson.read)"], "function function function\n"); c("-v", ["-v"], "0.19.0\n"); c("-I", ["-I", "lib/soma2.js", "-e", "print(inc)"], "7\n");
  c("limite de memoria", ["--memory-limit", "4M", "-e", "let a=[]; for(;;) a.push('x'.repeat(1e5)+a.length+Math.random())"], "", { cod: 1, erro: /^InternalError: out of memory/ });
  c("falta de memoria tem catch", ["--memory-limit", "2M", "memoria.js"], "true InternalError out of memory\n0 InternalError: out of memory\n1 InternalError: out of memory\n2 InternalError: out of memory\np InternalError: out of memory\n");
  c("-c com modelo que nao e executavel", ["-c", "args.js", "--exe", "args.js", "-o", join(tmp, v + "-modelo.exe")], "", { cod: 1, erro: /is not an executable/ });
  c("volta depois do erro no topo", ["volta1.js"], "s\nt1\nq\n", { cod: 1, erro: /^Error: topo\n/ }); c("volta depois do erro num timer", ["volta2.js"], "a\nt0\nn1\n", { cod: 1, erro: /^Error: x\n/ });
  c("repl", ["-i"], '3\n3\n{ a: 1, b: [ 1, "é", undefined ] }\n5\n42\nUncaught ReferenceError: nada is not defined\n    at <anonymous> (<evalScript>:1:1)\n14\nMap(1) { "k" => { z: null } }\n"a\\nb"\n', { entrada: '1+2\n_\n{a:1, b:[1,"é",undefined]}\nconst k = 5; k\nawait Promise.resolve(42)\nnada\nfunction f(x) {\n  return x * 2 // }\n}\nf(7)\nnew Map([["k",{z:null}]])\n`a\nb`\n' });
  c("repl linha em branco", ["-i"], "1\n3\n", { entrada: "function h() {\n\n  return 1\n}\nh()\n\n1+2\n" });
  c("repl .load", ["-i"], '7\n{ type: "b", key: null, props: { a: "1", children: "t" } }\nSyntaxError\n', { entrada: ".load carga.ts\n.load carga.tsx\ntry { std.evalScript('let q: number = 1') } catch (e) { print(e.name) }\n" });
  c("worker sem dono", ["solto.js"], "fim 0\nfim 1\nfim 2\ntarde so depois\neco eco um\neco eco dois\nDataCloneError DataCloneError TypeError DataCloneError 8\n0 0 true DataCloneError\n0 undefined\nvolta 7\n");
  c("argumentos de tipo no jsx", ["tipos.tsx"], '[{},{"items":[1]},{"children":"t"},{"x":"1","children":2},{},{},{"y":"2"},{"z":true,"children":"s"},{"v":7}]\n12\n');
  c("erros no worker", ["falhas.js"], "segue\ntratada\ndepois do topo\nantes de parar\nfim\n", { erro: /^Error: no timer\n.*\nPossibly unhandled promise rejection: Error: promise\n.*\nPossibly unhandled promise rejection: Error: async\n.*\nError: no topo\n.*\nTypeError: top-level await: the promise was never settled\n\s*$/ });
  for (const x of ["(a: number): number\n=> a", "async (a: number): Promise<number> // c\n=> a", "<T,>(a: T)\n: T /*\n*/ => a", "1 ? (a: number): number\n=> a : 2"]) c("quebra antes de => " + x, ["--ts", "-e", "const f = " + x], "", { cod: 1, erro: /unexpected newline before '=>'/ });
  c("pilha do bloco static", ["-e", "try { class C { static { throw new Error('a') } } } catch (e) { print(e.stack.split('\\n').length, /:0:/.test(e.stack)) }"], "3 false\n");
  c("std.writeFile com fatia", ["fatia.js", join(tmp, v + "-fatia.bin")], "9,8,7,6\n8,7\n8,7\n3,2\n9,8,7,6\n\n\n195,169\n9,8,7,6\nRangeError\n");
  c("erro com causa", ["causa.js"], "false false\n", { cod: 1, erro: /^RangeError: fim\n    at f \(causa\.js:1:\d+\)\n    at causa\.js:3:1\nCaused by: Error: causa\n    at f \(causa\.js:1:\d+\)\n    at causa\.js:3:1\n$/ });
  c("cause que nao e erro", ["-e", "for (const c of ['txt', 1, null, {a: 1}, [1]]) { const e = new Error('m', { cause: c }); e.stack = ''; console.log(e) }"], "error: m\n".repeat(5));
  c("--test262 segue a proposta", ["--test262", "proposta.js"], "true false undefined\n");
  for (const f of BUN) c(f + " como no Bun", [f], doBun[f]);
  c("jsx em .js", ["jsnojs.js"], "div true 2\n"); c("error no worker", ["clona.js"], CLONA);
  c("std.exit no worker", ["sai.js"], "antes 0\nantes 1\nasync\nantes 2\nantes 3\ntopo\nespera\nprincipal vivo\n");
  for (const x of ["&#x110000;", "&#1114112;", "&#-5;", "&#99999999999;"]) for (const s of [`<a>${x}</a>`, `<a b="${x}"/>`]) c("entidade " + s, ["--jsx", "-e", s], "", { cod: 1, erro: RegExp("^SyntaxError: JSX entity escape is too big: " + x.slice(1, -1).replace("#", "\\#") + "\n") });
  c("ordem dos campos", ["campos.ts"], '[{"q":7,"p":2,"x":2},{"a":5,"tag":"B","b":5,"c":3,"x":7,"y":2},{"a":3,"tag":"B","w":3,"z":1},{"a":1,"c":1,"k":5}]\n4 v,n\n');
  c("enum com colchetes e abstract", ["nomes.ts"], '{"2":"c","3":"d","4":"e f","10":"g","c":2,"d":3,"e f":4,"g":10} x\nfunction\nReferenceError: abstract is not defined\n');
  c("tipo de retorno na outra linha", ["retorno.ts"], "1 x 2 5 s3\ncaso\n"); c("nomes de json", ["nomes.mjs"], "a,b,com espaço,default a,b,com espaço,default 1 3 2 5 a,default default\n"); c("nomes de json com -m", ["-m", "nomes.mjs"], "a,b,com espaço,default a,b,com espaço,default 1 3 2 5 a,default default\n"); c("json com BOM", ["bom.mjs"], '{"a":[1,"é"]} true 2\n');
  c("descritores", ["desc.js"], `0 ${Array(3).fill("true,true,true,true,,false,TypeError,TypeError").join(" ")}\nsaida\narquivo 6 0\npipe um\ntimer\npipe dois\nfim 0\n`);
  c("mostrar nao gasta o iterador", ["consumo2.js"], CONSUMO2);
  c("key com spread", ["key.jsx"], '{"type":"b","key":"s","props":{"a":1}}\n{"type":"b","key":"k","props":{"a":1}}\n{"type":"b","key":"1","props":{"a":1,"children":"x"}}\n{"type":"b","key":"k","props":{"a":1,"children":[{"type":"i","key":null,"props":{}},{"type":"u","key":null,"props":{}}]}}\n{"type":"b","key":"s","props":{"a":1}}\n{"type":"b","key":"z","props":{"a":1}}\n{"key":"s","a":1}\n{"type":"b","key":null,"props":{}}\n[{"type":"b","key":null,"props":{"x":true,"a":"1"}}]\ntrue {"a":1}\n');
  c("JSX entre parenteses e colchetes", ["dentro.tsx"], '[["b","a"],["F",0],["F",["]",["oj",0],"2}"]]] {"a":["b",[["u","{"],1]]}\n["i",["b","it\'s ("]] [["b","/"]] {"y":2} [["b",")"],["a:b",0]] true,true\n["b","\'"] 2\n');
  c("jsxImportSource", ["fonte.jsx"], '[{"meu":"b","props":{"x":"1","children":"t"},"key":"k"},{"meu":"F","props":{"children":[{"meu":"i","props":{}},{"meu":"u","props":{}}]}}]\n');
  c("jsxImportSource que nao existe", ["semfonte.jsx"], "", { cod: 1, erro: /naoexiste/ });
  c("linhas em JSX", ["linha.jsx"], "8\n14\n15\n1 17\n17\n18\n"); c("linha do erro em JSX", ["lsint.jsx"], "", { cod: 1, erro: /SyntaxError.*\n.*lsint\.jsx:5:3/ });
  const EL = '{"type":"b","key":null,"props":{"x":"1"}}\n', src = 'console.log(JSON.stringify(<b x="1" />))';
  c("-e --jsx", ["--jsx", "-e", src], EL); c("stdin --jsx", ["--jsx", "-"], EL, { entrada: src });
  c("repl --jsx", ["--jsx", "-i"], '{ type: "b", key: "k", props: { a: 1, children: "t" } }\n3\n', { entrada: 'const p = {a:1}; <b {...p}\n  key="k">t</b>\n1+2\n' });
  c("-c com dois tipos", ["-c", "ts.ts", "-o", join(tmp, v + "-nao.exe")], "", { cod: 1, erro: /two different types/ });
  c("repl --ts", ["--ts", "-i"], "8\n", { entrada: "let n: number = 8\nn as number\n" });
  fila.push((async () => {   // -c
    for (const [arq, espera] of [["pacote.ts", TS], ["jsx.tsx", JSX], ["args.js", `2 ${v}-args.js.exe um\n`], ["fonte.jsx", 0]]) {
      const saida = join(tmp, `${v}-${arq}.exe`); caso(`${v} -c ${arq}`, q, ["-c", arq, "-o", saida], ""); await fila.at(-1);
      if (!existsSync(saida)) continue;
      const r = await vaga(async () => { const p = Bun.spawn([saida, "um"], { cwd: tmp, stdout: "pipe", stderr: "pipe" }); const r = [await new Response(p.stdout).text(), await new Response(p.stderr).text()]; await p.exited; return r; }); n++;
      if (r[0].replaceAll("\r\n", "\n") !== espera && espera || r[1] || !r[0]) { ruins++; console.log(`FALHOU ${v} programa de -c ${arq}`, r); } for (let k = 0; ; k++) try { rmSync(saida); break; } catch (e) { if (k > 20) throw e; await Bun.sleep(200); }
    }
  })());
}
for (let i = 0; i < fila.length; i++) await fila[i];
console.log(`${n - ruins} de ${n} passam`); process.exit(ruins ? 1 : 0);
