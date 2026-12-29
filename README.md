# QuickJX

QuickJX is a JavaScript engine and command line built on [QuickJS-ng] 0.19.0. It has the
features of ECMAScript 2026 and, from ES2027, Temporal, `using` and the new iterator methods,
plus Intl, and it runs TypeScript and JSX directly. There is no transpiler, no generated
source and no source map: the parser erases types as it reads them, turns the few constructs
that need code (enums, namespaces, parameter properties, decorators, JSX) straight into
bytecode, and reports errors at the line of the `.ts` file.

```sh
$ cat hello.tsx
enum Mode { Draft, Live }
interface Props { title: string; mode?: Mode }
const Card = ({ title, mode = Mode.Draft }: Props) => <card mode={Mode[mode]}>{title}</card>;
console.log(Card({ title: "hi" }));
console.log(new Intl.NumberFormat("pt-BR", { style: "currency", currency: "BRL" }).format(1234.5));
console.log(Temporal.PlainDate.from("2026-12-28").add({ days: 3 }).toString());

$ ./binary/qjx hello.tsx
{
  type: "card",
  key: null,
  props: {
    mode: "Draft",
    children: "hi",
  },
}
R$ 1.234,50
2026-12-31
```

What QuickJX adds to QuickJS-ng, inside the engine itself:

- **TypeScript and JSX in the parser**, from [quickts](#credits), extended with TC39
  decorators, `accessor` fields, namespaces that declare values, CommonJS and the automatic
  JSX runtime.
- **Intl** (ECMA-402) over ICU 79.1, loaded on first use.
- **Temporal**, with the time zones and calendars of ICU when Intl is present.
- **CommonJS and `node_modules`**: `require`, `module.exports` and packages found as Bun
  finds them.
- **Behavior as in [Bun]**, where the language leaves it to the runtime, and **TypeScript as
  in tsc**: see [Compatibility](#compatibility).

It builds two executables:

| Executable | What it has |
|---|---|
| `qjs` | the engine, TypeScript, JSX and Temporal (UTC, fixed offsets and the ISO calendar) |
| `qjx` | all of `qjs`, plus Intl and the ICU time zones and calendars for Temporal |

## Layout

| Folder | What it holds |
|---|---|
| `binary/` | the executables that `zig build` makes |
| `sample/` | small programs that use the engine |
| `source/engine/` | the QuickJS-ng engine, `quickjs-libc` and `qjsc` |
| `source/ts/` | quickts: TypeScript and JSX in the parser |
| `source/intl/` | Intl over ICU |
| `source/temporal/` | Temporal |
| `source/cli/` | the `qjs` and `qjx` command line |
| `source/embed/` | shims and checks for the objects of `zig build static` on Windows, and `build-objs.bat`, which builds them with clang-cl |
| `suites/bench/` | the benchmarks, with the V8 benchmark suite (version 7) in `suites/bench/v8/` |
| `suites/cli/` | the command line tests |
| `suites/quickjs/` | QuickJS-ng's engine tests and C API tests |
| `suites/test262/` | the test262 runner, its configuration and the test262 submodule |
| `suites/typescript/` | the runner of the TypeScript suite and its list of known failures |
| `vendor/` | sources from other projects that the build uses, such as ICU |

## Building

QuickJX builds with [Zig] 0.17.1 alone. The CI builds and tests it on Linux and Windows:

```sh
zig build                                   # qjs, without Intl
zig build -Dicu=vendor/icu/source           # qjs and qjx, with Intl (ICU 79.1)
zig build qjsc                              # qjsc, quickjs-ng's compiler of JavaScript to bytecode or C
zig build static                            # the engine as objects in binary/static/, to link
zig build bench                             # bench-embed, the C API benchmark of suites/bench/
```

The executables go to `binary/`. For `qjx`, unpack the ICU 79.1 sources in `vendor/` first:

```sh
curl -LO https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
tar xzf icu4c-79.1-sources.tgz -C vendor
rm icu4c-79.1-sources.tgz
zig build -Dicu=vendor/icu/source
```

In PowerShell, from the root of the repository, `curl` is another command, so call `curl.exe`:

```powershell
curl.exe -LO https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
tar -xzf icu4c-79.1-sources.tgz -C vendor
Remove-Item icu4c-79.1-sources.tgz
zig build -Dicu=vendor/icu/source
```

On Windows the default target uses the MSVC ABI.

## Using it

The examples call `qjx` by name: put `binary/` on your `PATH`, or write `./binary/qjx`
(`.\binary\qjx.exe` in PowerShell). `app.ts` stands for a file of yours.

```sh
qjx app.ts                     # TypeScript, JSX, modules and JSON, chosen by the file's extension
qjx -e "print(6 * 7)"          # evaluate an expression
qjx --ts -e "let a: number = 1; print(a)"
qjx -i                         # interactive mode
qjx -c app.ts -o app           # a standalone executable (app.exe on Windows), with the files that app.ts imports
```

`qjx -h` lists every option. The extension of a file, in upper or lower case, decides how it
is read, for the file that is run and for the files that it imports:

| Extension | TypeScript | JSX |
|---|---|---|
| `.ts`, `.mts`, `.cts` | on | off |
| `.tsx` | on | on |
| `.jsx`, `.js` | off | on |
| `.mjs`, `.cjs`, `.json` | off | off |
| none, or any other | on | on |

How a file runs:

- **ES module:** a file with `import` or `export`, a `.mjs` or `.mts`, and any file that is not
  a valid script.
- **CommonJS:** a `.cjs` or `.cts` file, and a file without `import` or `export` that uses
  `module`, `exports` or `require`. It gets `require`, `module`, `exports`, `__filename` and
  `__dirname`, as in Bun.
- **Script:** any other file. A TypeScript file runs in strict mode, as tsc emits it
  (`"use strict"`); a JavaScript file does not, as in Bun.

Timers and `setImmediate` are global, and `qjs:std`, `qjs:os` (with `Worker`) and `qjs:bjson`
are there as in QuickJS-ng.

**Modules and packages.** A relative path may leave out the extension or name a folder, as in
Bun: `./a` finds `a.ts`, `a.tsx`, `a.js`... or `a/index.ts`, and `./a.js` finds `a.ts` when
there is no `a.js`. A bare name such as `pkg` or `@scope/pkg/x` is looked for:

1. in the `paths` and `baseUrl` of the importer's `tsconfig.json`;
2. in the `imports` (`#x`) or the own name of the nearest `package.json`;
3. in the `node_modules` folders from the importer's folder up, with the package's `exports`
   (conditions `bun`, `node`, `import` or `require`, and `default`, in the package's order),
   else `main`, `index` and `module`.

`require()` loads CommonJS, JSON and ES modules (it gives an ES module's namespace, and throws
for one with top-level `await`), with `require.resolve`, `require.cache` and `require.main`. An
ES module can `import` a CommonJS module: `module.exports` is its default export, or
`exports.default` when `exports.__esModule` is set, and its keys are named exports. As in Bun,
the CommonJS module runs while the module graph loads, before the ES modules beside it.

A promise rejected with no handler stops the program with the error and exit code 1, as in
Bun, also when nothing else is left to run.

**JSX.** By default an element becomes a call to the automatic runtime, as with tsc and Babel:

```jsx
<tag a={x}>{child}text</tag>
// → jsx("tag", { a: x, children: [child, "text"] })   imported from "react/jsx-runtime"
```

The comments `@jsxRuntime`, `@jsxImportSource`, `@jsx` and `@jsxFrag` choose another runtime,
or the classic `React.createElement`. When no `react` module is found, the command line uses a
small built-in runtime that makes plain `{ type, key, props }` objects, as in the example above.

## TypeScript

**Erased**, with nothing emitted:

- type annotations everywhere a binding, parameter, return value or class field can have
  one, with the `?` and `!` markers
- `interface`, `type`, `declare`, `abstract`, type-only namespaces, `import type` and
  `export type`
- generics in declarations, calls (`f<T>(x)`), `new X<T>()`, arrows and JSX elements
- `as`, `as const`, `satisfies`, `x!`, and the legacy `<T>value` assertion in `.ts` files
- class modifiers (`public`, `private`, `protected`, `readonly`, `override`, `declare`),
  `implements`, index signatures and overload signatures
- the whole type grammar: unions, intersections, conditional and mapped types, `keyof`,
  `typeof`, `infer`, tuples, template literal types and type predicates
- declaration files (`.d.ts`, `.d.mts`, `.d.cts` and, as in tsc, `.d.css.ts` and the like),
  which are read as if every statement began with `declare`: `export const x: T;`,
  `export as namespace X`... A declaration file runs nothing and exports nothing, so a file
  that imports it can only take types from it.

**Turned into code:**

- `enum`, with computed members, string members and reverse mappings
- constructor parameter properties
- namespaces that declare values, declaration merging and `import x = A.B`
- TC39 decorators and `accessor` fields, also in plain JavaScript
- JSX and fragments

- legacy decorators (`experimentalDecorators`), with `emitDecoratorMetadata`
- `import x = require("m")` and `export = x`

**`tsconfig.json`.** For each TypeScript file, `qjx` reads the nearest `tsconfig.json` from the
file's folder up, with `extends` and the comments and trailing commas that tsc allows. These
options change what runs; every other option is ignored:

| Option | What it does |
|---|---|
| `experimentalDecorators` | decorators are the legacy ones, called as tsc's `__decorate` calls them |
| `emitDecoratorMetadata` | legacy decorators also get `design:type`, `design:paramtypes` and `design:returntype` |
| `useDefineForClassFields`, `target` | `false`, or a target below ES2022 without the option, assigns class fields in the constructor instead of defining them |
| `strict`, `strictNullChecks` | how `emitDecoratorMetadata` writes a type with `null` or `undefined` |
| `paths`, `baseUrl` | where a bare import is found, as Bun reads them |

QuickJX reads types without checking them, so `emitDecoratorMetadata` writes what the source
shows: a class, an interface (as `Object`), a primitive, an array, a function type, or an enum
declared in the same file. A type that only the checker knows, such as an alias from another
file, becomes `Object`.

QuickJX is a parser, not a type checker: it accepts some code that tsc refuses, so keep running
tsc for type errors.

## Embedding

The engine's C API is QuickJS-ng's. To add the rest to a context:

```c
#include "quickjs.h"
#include "quickintl.h"      /* link quickintl.c, quickintl_icu.cpp and ICU */
#include "quicktemporal.h"  /* link quicktemporal.c */

JS_AddIntrinsicIntl(ctx);
JS_AddIntrinsicTemporal(ctx, JS_GetIntlTemporalHost());
```

`JS_Eval` takes four more flags, and `quickts_eval_flags()` picks the ones that a file name
gives (TypeScript, JSX and declaration files):

```c
#define JS_EVAL_FLAG_TYPESCRIPT     (1 << 8)   /* erase TypeScript */
#define JS_EVAL_FLAG_JSX            (1 << 9)   /* turn JSX into calls */
#define JS_EVAL_FLAG_COMMONJS       (1 << 11)  /* tell an ES module from CommonJS by its source */
#define JS_EVAL_FLAG_TS_DECLARATION (1 << 14)  /* a .d.ts file: check it, run nothing */

JSValue v = JS_Eval(ctx, src, len, "app.tsx", JS_EVAL_TYPE_MODULE | quickts_eval_flags("app.tsx"));
```

Code evaluated without these flags goes through the JavaScript parser unchanged.

### Objects to link into other programs

```sh
zig build static
```

builds the engine (`quickjs.c`, `libregexp.c`, `libunicode.c` and `dtoa.c`, with TypeScript and
JSX, without Intl and Temporal) as objects in `binary/static/`, with `quickjs.h`, for a program in
any language that links object files. The program supplies four functions that `libregexp.c`
calls, and can forward them to the engine's own, which `quickjs.c` names `qjx_lre_*`:

```c
void *lre_realloc(void *opaque, void *ptr, size_t size)       { return qjx_lre_realloc(opaque, ptr, size); }
bool lre_check_stack_overflow(void *opaque, size_t size)      { return qjx_lre_check_stack_overflow(opaque, size); }
int lre_check_timeout(void *opaque)                           { return qjx_lre_check_timeout(opaque); }
const uint64_t *lre_hash_key(void *opaque)                    { return qjx_lre_hash_key(opaque); }
```

On Windows the objects are for the Microsoft ABI and need no C library at link time: they name
no default library, their Win32 calls go through the thunks of `qts_rt.obj`, and `qts_shim.obj`
and `qts_int128.obj` bring the rest. Each COFF section symbol gets a name of its own, for linkers
that look symbols up by name, and the build links a DLL from the objects alone to check that no
symbol is missing. `source/embed/build-objs.bat` builds the same objects with clang-cl.

## Compatibility

QuickJX has three references:

- **JavaScript:** ECMAScript 2026, with the proposals for ES2027 that test262 covers. test262
  passes whole.
- **TypeScript:** TypeScript 7, the tsc that compiles it to JavaScript. In TypeScript, tsc
  decides: a TypeScript file runs as tsc's JavaScript for it would run, even where Bun does
  otherwise. For example, a `.ts` file without `import` or `export` is a script in strict mode,
  as tsc emits it, where Bun runs it in sloppy mode.
- **Runtime:** [Bun] 1.5.0, wherever the language leaves the behavior to the runtime: the output
  of `console` and the inspector, error messages and stack traces, the order of timers and
  immediates, how a file is told apart as an ES module or CommonJS, CommonJS itself, and how a
  module or package is found. When the two differ there, QuickJX is the one that changes. The
  command line tests check this against Bun's output, kept in `suites/cli/bun/`.

## Differences from QuickJS-ng

- Error messages are those of the reference, for example
  `undefined is not an object (evaluating 'u.x')`.
- Running out of memory throws an `InternalError` that a script can catch, and a string that is
  too long throws `RangeError: Out of memory`.
- A growable `SharedArrayBuffer` needs no allocator hooks: `maxByteLength` is allocated up front.
- The atom table has more names, so bytecode written by QuickJS-ng or by an older QuickJX must be
  compiled again.
- The engine holds no JavaScript: `Array.fromAsync`, `Iterator.zip` and `Iterator.zipKeyed`, which
  QuickJS-ng writes in JavaScript and embeds as bytecode, are written in C, so the objects of
  `zig build static` are native code alone.

## Tests

```sh
binary/qjx suites/cli/run.js [qjs|qjx] [folder of the executables]
```

`suites/cli/run.js` runs the command line tests of `qjs` and `qjx` in `binary/`, and needs
nothing but `qjx` itself to run. Some of them compare with Bun's own output, kept in
`suites/cli/bun/`. `suites/cli/bun-refs.js` writes those files again with Bun, or with
`--check` only says which ones a Bun version prints differently; the tests never run Bun.

The engine tests are QuickJS-ng's:

```sh
zig build suites
binary/api-test
binary/run-test262 -c suites/quickjs/tests.conf
```

test262 runs whole, `intl402/` and `staging/` included, with no feature skipped. For that,
`run-test262` needs Intl and Temporal, which it has when the suites are built with ICU.
test262 is a submodule that git does not fetch by itself. The repository pins it to
[tc39/test262] commit `3bdf15a`, of December 20, 2026, which has 103966 test cases, counting
strict and sloppy mode apart. Fetch it once, then run it from
`suites/test262`, where the list of known errors, `test262_errors.txt`, has its paths:

```sh
zig build suites -Dicu=vendor/icu/source
git submodule update --init --checkout --depth 1 suites/test262/test262
cd suites/test262
../../binary/run-test262 -c test262.conf -a
```

Some tests check the exact bytes of their files, so the files must keep their LF line endings.
Where git turns them into CRLF, as with `core.autocrlf=true` on Windows, check the submodule
out again without that, from the root of the repository:

```sh
git -C suites/test262/test262 config core.autocrlf false
git -C suites/test262/test262 rm -rq --cached .
git -C suites/test262/test262 reset -q --hard
```

`run-test262` exits with 0 even when a test fails, so read its summary: a test that fails and
is not in `test262_errors.txt` counts as new, and one in the list that passes counts as fixed.
`-u` writes the list again. All 103966 cases pass, so the list is empty:
`Result: 0/103966 errors`.

The TypeScript suite is the `tests/cases/compiler` and `tests/cases/conformance` folders of
[microsoft/TypeScript], with the baselines that tsc writes for them. Most of those cases test the
type checker, and QuickJX erases types without checking them, so `suites/typescript/run.js`
measures what QuickJX does with them:

- **parse:** every file that tsc reads without a syntax error compiles in `qjx`, read as `qjx`
  reads it from disk, with the case's options in a `tsconfig.json`. Files that tsc reads with an
  error that makes the source invalid (TS1xxx, a duplicate declaration, a type in a `.js` file
  and the like) do not count, nor files whose JavaScript from tsc does not compile either.
- **run:** in the cases that tsc compiles without any error, the main file behaves, run by `qjx`,
  as the JavaScript that tsc wrote for it, also run by `qjx`: the same output, exit code and kind
  of error. A case with a type error does not count, since tsc only shows what it would emit
  there, and neither do cases whose JavaScript does not run in `qjx` (tsc's helpers, a module
  that is not in the case) or whose output is random.

Where tsc's JavaScript breaks ECMAScript, such as a JSON file with a trailing comma that tsc
reads, QuickJX follows ECMAScript. `run.js` lists those cases, with the reason for each, and
the summary counts them apart.

The comment at the top of `run.js` has the details. The suite is not in the repository: the
runner reads it from `suites/typescript/TypeScript`, a sparse checkout of TypeScript commit
`89f3317`, of December 23, 2026, which has 13311 cases (about 330 MB). Fetch it once, from the
root of the repository:

```sh
git init suites/typescript/TypeScript
cd suites/typescript/TypeScript
git remote add origin https://github.com/microsoft/TypeScript
git sparse-checkout set tsc/testdata/tests/cases/compiler tsc/testdata/tests/cases/conformance tsc/testdata/baselines/reference/compiler tsc/testdata/baselines/reference/conformance
git fetch --depth 1 --filter=blob:none origin 89f33179f4362995cc4a9d523e49493f52127b31
git checkout FETCH_HEAD
cd ../../..
binary/qjx suites/typescript/run.js
```

A whole run takes about 4 minutes with 8 processes (`-j` changes that); `-p` measures only
parse, which takes seconds, and `-f text` takes only the cases whose path has `text`. As with
test262, the failures in `suites/typescript/typescript_errors.txt` are known, the summary names
new failures and known ones that now pass, and `-u` writes the list again. The list is empty:
every file and case that does not pass is one of the 14 exceptions, where QuickJX follows
ECMAScript.

```
parse: 14753 of 14759 files compile (99.96%)
run: 4774 of 4782 cases behave as tsc's JavaScript (99.83%)
exceptions, where qjx follows ECMAScript and tsc does not: 14 of 14
```

**All of it at once.** `test.sh` on Linux and `test.bat` on Windows, at the root, fetch what is
missing (Zig 0.17.1, ICU, test262 and the TypeScript suite, at the versions above), build `qjs`
and `qjx`, and run every suite in order: the command line tests, the quickjs-ng tests,
`api-test`, the TypeScript suite and test262. `test.bat` uses the `zig` on the `PATH`, whatever
its version, and `test.sh` uses it when it is 0.17.1. Downloads are kept in
`~/Downloads/quickjx-deps` (in `%USERPROFILE%\Downloads` itself on Windows, or in the folder in
`QUICKJX_CACHE`) and copied from there, so a new clone downloads nothing again. Each run writes `quickjx-test-linux.log` or `quickjx-test-windows.log`, with the
commit, a summary and then the details.

The CI in `.github/workflows/ci.yml` runs the command line tests, `api-test` and the build of
the suites and test262 on Linux and Windows, and the quickjs-ng tests on Linux, for every push
to `main` and every pull request.

## Benchmarks

`suites/bench/run.js` measures the engine, so that a change that should make it faster shows by
how much. It runs with `qjs` itself:

```sh
zig build && zig build bench
binary/qjs suites/bench/run.js                      # every group, 3 rounds
binary/qjs suites/bench/run.js regexp props         # some groups (--list names them)
binary/qjs suites/bench/run.js --base other/qjs     # against another build, in the same rounds
binary/qjs suites/bench/run.js --save a.json        # keep the results ...
binary/qjs suites/bench/run.js --compare a.json     # ... and compare with them later
```

| Group | What it measures |
|---|---|
| `v8` | the V8 benchmark suite, version 7: Richards, DeltaBlue, Crypto, RayTrace, EarleyBoyer, RegExp, Splay, NavierStokes (scores, higher is better) |
| `micro` | quickjs-ng's `suites/quickjs/tests/microbench.js`: calls, arrays, strings, numbers |
| `regexp` | searches, global matches, replace, split and a sticky tokenizer on a 380 KB text |
| `props` | property reads and writes on one, four and sixteen object shapes, methods, getters |
| `builtins` | `Array.fromAsync`, `Iterator.zip` and `Iterator.zipKeyed` |
| `console` | `console.log`, and `console.Console`, which formats with `util.inspect` |
| `startup` | starting the engine and quitting |
| `transpile` | reading a 4000-line TypeScript file and a JSX file of 400 components |
| `embed` | the C API, as a program in another language calls the engine (`binary/bench-embed`) |

Each group runs in processes of its own. In the groups of `suites/bench/cases/`, each benchmark
warms up and then runs in growing batches for half a second of CPU time (`--time` changes it; on
Windows it is time on the clock). The table gives, for each benchmark, the median of the rounds
and their spread, the distance from the fastest round to the slowest against the median: a
change smaller than the spread is noise. With `--base` or `--compare` it adds the change,
positive when this build is faster, and their geometric mean for the whole run. Close other
programs while it runs; a whole run takes some minutes.

`./test.sh bench` and `test.bat bench` do it all against `origin/main` (or the commit in
`QUICKJX_BENCH_BASE`): they build this tree, and that commit in `.deps/bench-base`, run both in
the same rounds and keep the results in `quickjx-bench-linux.json` or
`quickjx-bench-windows.json`. The step is not part of the default run, nor of the CI, whose
machines are too noisy to measure on.

## Credits

- **[QuickJS]** by Fabrice Bellard and Charlie Gordon: the engine.
- **[QuickJS-ng]** by Ben Noordhuis, Saúl Ibarra Corretgé and its contributors: the fork that
  QuickJX is built on.
- **[quickts]** by Marius Andra, written for [FrameOS]: most of QuickJX's TypeScript and JSX code,
  which is type erasure, enums, parameter properties and JSX. QuickJX added decorators, `accessor`
  fields, namespaces that declare values, CommonJS and the automatic JSX runtime on top of it.
- **[ICU]** by the Unicode Consortium, under the Unicode license: Intl.
- **[ICU4X]** by the Unicode Consortium, under the Unicode license: the table of the Chinese
  calendar from 1900 to 2102, which follows the Purple Mountain and Hong Kong observatories.
- **The V8 benchmark suite**, version 7, by the V8 project authors and the authors named in its
  files, under the licenses in those files: `suites/bench/v8/`.

## License

MIT, as QuickJS, QuickJS-ng and quickts; see [LICENSE](LICENSE). Their copyright notices are
kept there unchanged, and the QuickJX additions are Copyright (c) 2026 Elienay C. Macedo, under the
same terms.

[QuickJS]: https://bellard.org/quickjs/
[QuickJS-ng]: https://github.com/quickjs-ng/quickjs
[quickts]: https://github.com/FrameOS/quickts
[FrameOS]: https://github.com/FrameOS/frameos
[ICU]: https://icu.unicode.org
[ICU4X]: https://github.com/unicode-org/icu4x
[Zig]: https://ziglang.org
[Bun]: https://bun.sh
[microsoft/TypeScript]: https://github.com/microsoft/TypeScript
[tc39/test262]: https://github.com/tc39/test262
