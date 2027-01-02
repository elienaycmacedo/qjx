# Wirch

Wirch is a JavaScript engine and runtime built on [QuickJS-ng] 0.19.0. It has the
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

$ ./output/bin/wirch hello.tsx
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

What Wirch adds to QuickJS-ng, inside the engine itself:

- **TypeScript and JSX in the parser**, from [quickts](#credits), extended with TC39
  decorators, `accessor` fields, namespaces that declare values, CommonJS and the automatic
  JSX runtime.
- **Intl** (ECMA-402) over ICU 79.1, loaded on first use.
- **Temporal**, with the time zones and calendars of ICU when Intl is present.
- **CommonJS and `node_modules`**: `require`, `module.exports` and packages found as Bun
  finds them.
- **Behavior as in [Bun]**, where the language leaves it to the runtime, and **TypeScript as
  in tsc**: see [Compatibility](#compatibility).

It builds one executable, `wirch`: the engine, TypeScript, JSX, Temporal and Intl, with the ICU
time zones and calendars. The platform tools come to it later. The engine without Intl is there
for embedding, as the objects of `./build.sh static`.

`qjs` is left to QuickJS and QuickJS-ng, so that they can sit on the same `PATH`.

## Layout

| Folder | What it holds |
|---|---|
| `output/` | what the build makes and downloads, not kept in git: `bin/` the executables, `lib/` the objects of `zig build static`, `log/` the logs of the test runs, `tmp/` the downloads |
| `sample/` | small programs that use the engine |
| `source/engine/` | the engine, `wirch.c` with `wirch.h`, which includes its parts in `core/` in order (`base/`, `object/`, `vm/`, `compiler/`, `builtins/`), and `quickjs-libc` and `qjsc` from QuickJS-ng |
| `source/syntax/ts/` | quickts: TypeScript and JSX in the parser |
| `source/locale/` | Intl over ICU |
| `source/chrono/` | Temporal |
| `source/export/` | shims and checks for the objects of `zig build static` on Windows, and `build-objs.bat`, which builds them with clang-cl |
| `source/runner/` | the command line of `wirch`, and `fetch.zig`, which downloads what the build needs |
| `suites/bench/` | the benchmarks, with the V8 benchmark suite (version 7) in `suites/bench/v8/` |
| `suites/cli/` | the command line tests |
| `suites/engine/` | QuickJS-ng's engine tests and C API tests |
| `suites/test262/` | the test262 runner and its configuration |
| `suites/typescript/` | the runner of the TypeScript suite and its list of known failures |
| `vendor/` | sources from other projects that are kept in git |

## Building

Wirch builds with [Zig] 0.17.1 alone. `build.sh` (Linux) and `build.bat` (Windows) run
`zig build` with the `zig` on the `PATH` when it is 0.17.1, and otherwise download that version
once to `output/tmp/`; their arguments go to `zig build`, and calling `zig build` yourself works
the same. The CI builds and tests on Linux and Windows.

```sh
./build.sh                    # wirch, into output/bin/
./build.sh static             # the engine as objects, to link into other programs, into output/lib/
./build.sh qjsc               # qjsc, quickjs-ng's compiler of JavaScript to bytecode or C
./build.sh bench              # wirch and bench-embed, the C API benchmark of suites/bench/
./build.sh others             # Bellard's QuickJS and quickjs-ng, for the benchmarks (see Benchmarks)
./build.sh test               # every test suite (see Tests)
```

On Windows, write `build.bat` for `./build.sh`. Nothing has to be fetched by hand: the first
build downloads the ICU 79.1 sources to `output/tmp/` and checks them by their SHA-256.
`-Dicu=PATH` uses the `icu/source` folder of an ICU 79.1 that you have instead. On Windows the
default target uses the MSVC ABI.

## Using it

The examples call `wirch` by name: put `output/bin/` on your `PATH`, or write
`./output/bin/wirch` (`.\output\bin\wirch.exe` in PowerShell). `app.ts` stands for a file of yours.

```sh
wirch app.ts                     # TypeScript, JSX, modules and JSON, chosen by the file's extension
wirch -e "print(6 * 7)"          # evaluate an expression
wirch --ts -e "let a: number = 1; print(a)"
wirch -i                         # interactive mode
wirch -c app.ts -o app           # a standalone executable (app.exe on Windows), with the files that app.ts imports
```

`wirch -h` lists every option. The extension of a file, in upper or lower case, decides how it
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

**`tsconfig.json`.** For each TypeScript file, `wirch` reads the nearest `tsconfig.json` from the
file's folder up, with `extends` and the comments and trailing commas that tsc allows. These
options change what runs; every other option is ignored:

| Option | What it does |
|---|---|
| `experimentalDecorators` | decorators are the legacy ones, called as tsc's `__decorate` calls them |
| `emitDecoratorMetadata` | legacy decorators also get `design:type`, `design:paramtypes` and `design:returntype` |
| `useDefineForClassFields`, `target` | `false`, or a target below ES2022 without the option, assigns class fields in the constructor instead of defining them |
| `strict`, `strictNullChecks` | how `emitDecoratorMetadata` writes a type with `null` or `undefined` |
| `paths`, `baseUrl` | where a bare import is found, as Bun reads them |

Wirch reads types without checking them, so `emitDecoratorMetadata` writes what the source
shows: a class, an interface (as `Object`), a primitive, an array, a function type, or an enum
declared in the same file. A type that only the checker knows, such as an alias from another
file, becomes `Object`.

Wirch is a parser, not a type checker: it accepts some code that tsc refuses, so keep running
tsc for type errors.

## Embedding

The engine's C API is QuickJS-ng's. To add the rest to a context:

```c
#include "wirch.h"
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

builds the engine (`wirch.c`, `libregexp.c`, `libunicode.c` and `dtoa.c`, with TypeScript and
JSX, without Intl and Temporal) as objects in `output/lib/`, with `wirch.h`, for a program in
any language that links object files. The program supplies four functions that `libregexp.c`
calls, and can forward them to the engine's own, which `wirch.c` names `wirch_lre_*`:

```c
void *lre_realloc(void *opaque, void *ptr, size_t size)       { return wirch_lre_realloc(opaque, ptr, size); }
bool lre_check_stack_overflow(void *opaque, size_t size)      { return wirch_lre_check_stack_overflow(opaque, size); }
int lre_check_timeout(void *opaque)                           { return wirch_lre_check_timeout(opaque); }
const uint64_t *lre_hash_key(void *opaque)                    { return wirch_lre_hash_key(opaque); }
```

On Windows the objects are for the Microsoft ABI and need no C library at link time: they name
no default library, their Win32 calls go through the thunks of `qts_rt.obj`, and `qts_shim.obj`
and `qts_int128.obj` bring the rest. Each COFF section symbol gets a name of its own, for linkers
that look symbols up by name, and the build links a DLL from the objects alone to check that no
symbol is missing. `source/export/build-objs.bat` builds the same objects with clang-cl.

## Compatibility

Wirch has three references:

- **JavaScript:** ECMAScript 2026, with the proposals for ES2027 that test262 covers. test262
  passes whole.
- **TypeScript:** TypeScript 7, the tsc that compiles it to JavaScript. In TypeScript, tsc
  decides: a TypeScript file runs as tsc's JavaScript for it would run, even where Bun does
  otherwise. For example, a `.ts` file without `import` or `export` is a script in strict mode,
  as tsc emits it, where Bun runs it in sloppy mode.
- **Runtime:** [Bun] 1.5.0, wherever the language leaves the behavior to the runtime: the output
  of `console` and the inspector, error messages and stack traces, the order of timers and
  immediates, how a file is told apart as an ES module or CommonJS, CommonJS itself, and how a
  module or package is found. When the two differ there, Wirch is the one that changes. The
  command line tests check this against Bun's output, kept in `suites/cli/bun/`.

## Differences from QuickJS-ng

- Error messages are those of the reference, for example
  `undefined is not an object (evaluating 'u.x')`.
- Running out of memory throws an `InternalError` that a script can catch, and a string that is
  too long throws `RangeError: Out of memory`.
- A growable `SharedArrayBuffer` needs no allocator hooks: `maxByteLength` is allocated up front.
- The atom table has more names, so bytecode written by QuickJS-ng or by an older Wirch must be
  compiled again.
- The engine holds no JavaScript: `Array.fromAsync`, `Iterator.zip` and `Iterator.zipKeyed`, which
  QuickJS-ng writes in JavaScript and embeds as bytecode, are written in C, so the objects of
  `zig build static` are native code alone.
- A `JSValue` is 8 bytes on 64-bit targets, as on 32-bit ones (NaN boxing): the top 16 bits hold
  the tag and the low 48 bits an int32, a bool or a pointer, and a double is stored with its bits
  moved so that it lands on no tag. The tag numbers differ from QuickJS-ng's, so a program that
  links the objects of `zig build static` must be compiled again with this `wirch.h`, and a
  binding that copies the layout must follow it, or go through the functions of `qts_shim.c`.
  The engine keeps its objects below 2^48, and an allocation that lands above fails as out of
  memory. `-DJS_NAN_BOXING=0` builds the 16-byte value of QuickJS-ng, for comparison only, and
  `-DJS_CHECK_PTR48=1` has `JS_MKPTR` stop the program on a pointer above 2^48.
- The global console and the timers are written in C (`source/runner/console.c`), with Bun's
  output; `console.Console` and `util.inspect` are JavaScript that loads at its first use.
- The objects of `Intl` and `Temporal` are made at their first use (`JS_DefinePropertyLazy`),
  and Intl's also when a method that formats, such as `toLocaleString` or `localeCompare`,
  first runs. To tell a script from a module, `wirch` compiles the source as a script in its own
  context, and only a source that fails as one goes to `JS_DetectModule`, which makes a runtime
  of its own.
- Date reads the local time zone from an ICU time zone alone, without an ICU calendar, whose
  first use loads the week data and the likely subtags of the default locale. DateTimeFormat names
  its ICU locale itself, since ICU's first reading of a `-u-` extension loads every key and type of
  CLDR. The first `getHours()` of a program costs a tenth of what it did, and the first
  DateTimeFormat a quarter.
- `s += x` on a local string that nothing else holds appends in the space left at the end of
  its buffer, instead of making a new string for each addition.
- A read or write of a global `let`, `const` or `class` from a function is cached at its site,
  as one of a property of the global object is. `i++` on a `let` whose value is not used needs no
  copy of the old value, as on a `var`.
- A getter is called from the field read itself, with no second lookup, and a getter on a
  prototype goes in the site's prototype cache, as a method does.
- The strings of the integers 0 to 1023 are made once per runtime and shared, as the keys of a
  for-in over an array, of `Object.keys`, and as the result of `String(n)`, `n + ""` and
  `n.toString()`. A for-in over a plain array skips the lookup of an element that its index
  shows to be there.
- A comparison of an integer with a float converts each side with a branch on its tag: written as
  a select, the compiler made both conversions and the comparison ran about three times slower.
- `replace` and `replaceAll` with a plain global regexp and a replacement string that holds no
  `$` build the result from the matches directly, with no match object for each one.
- `wirch` ends without freeing the runtime object by object, since the system takes back all of
  a process's memory at once; this is about a quarter of the time of `wirch -q`. `-d`, `-T` and
  the variable `WIRCH_FREE_AT_EXIT` keep the full teardown, and the cli suite sets that variable
  for every case. A program that embeds the engine still frees everything with
  `JS_FreeRuntime`.

## Tests

```sh
./build.sh test                        # every suite but bench
./build.sh test -- engine test262      # some of them
./build.sh test-cli                    # one of them
```

`zig build test` builds what the suites need, downloads their data to `output/tmp/` the first
time (test262 and the TypeScript suite, at the commits pinned in `build.zig`), and runs them in
order with `suites/run.js`: `cli`, `typescript`, `engine`, `static` and `test262`, and `bench`
when it is asked for. Every step runs even when an earlier one fails. The log,
`output/log/test-linux.log` or `output/log/test-windows.log`, starts with the commit and a
summary of the steps, and the output of each step follows. Each suite also runs on its own, as
below.

**cli.** `suites/cli/run.js` runs the command line tests of `wirch` in `output/bin/`, and
needs nothing but `wirch` itself to run:

```sh
output/bin/wirch suites/cli/run.js [wirch] [folder of the executables]
```

Some of them compare with Bun's own output, kept in `suites/cli/bun/`. `suites/cli/bun-refs.js`
writes those files again with Bun, or with `--check` only says which ones a Bun version prints
differently; the tests never run Bun.

**engine.** The engine tests are QuickJS-ng's, run with the engine alone, as they expect:

```sh
output/bin/api-test
output/bin/run-test262-core -c suites/engine/tests.conf
```

**test262** runs whole, `intl402/` and `staging/` included, with no feature skipped, with
`run-test262`, which has Intl and Temporal. The build pins [tc39/test262] to commit `3bdf15a`, of
December 20, 2026, which has 103966 test cases, counting strict and sloppy mode apart, and
downloads it to `output/tmp/test262` with its LF line endings, which some tests check. It runs
from `suites/test262`, where the list of known errors, `test262_errors.txt`, has its paths:

```sh
cd suites/test262
../../output/bin/run-test262 -c test262.conf -a
```

`run-test262` exits with 0 even when a test fails, so read its summary: a test that fails and
is not in `test262_errors.txt` counts as new, and one in the list that passes counts as fixed.
`-u` writes the list again. All 103966 cases pass, so the list is empty:
`Result: 0/103966 errors`.

**typescript.** The TypeScript suite is the `tests/cases/compiler` and `tests/cases/conformance`
folders of [microsoft/TypeScript], with the baselines that tsc writes for them. Most of those
cases test the type checker, and Wirch erases types without checking them, so
`suites/typescript/run.js` measures what Wirch does with them:

- **parse:** every file that tsc reads without a syntax error compiles in `wirch`, read as `wirch`
  reads it from disk, with the case's options in a `tsconfig.json`. Files that tsc reads with an
  error that makes the source invalid (TS1xxx, a duplicate declaration, a type in a `.js` file
  and the like) do not count, nor files whose JavaScript from tsc does not compile either.
- **run:** in the cases that tsc compiles without any error, the main file behaves, run by `wirch`,
  as the JavaScript that tsc wrote for it, also run by `wirch`: the same output, exit code and kind
  of error. A case with a type error does not count, since tsc only shows what it would emit
  there, and neither do cases whose JavaScript does not run in `wirch` (tsc's helpers, a module
  that is not in the case) or whose output is random.

Where tsc's JavaScript breaks ECMAScript, such as a JSON file with a trailing comma that tsc
reads, Wirch follows ECMAScript. `run.js` lists those cases, with the reason for each, and the
summary counts them apart.

The comment at the top of `run.js` has the details. The build downloads the suite to
`output/tmp/typescript`, a sparse checkout of TypeScript commit `89f3317`, of December 23, 2026,
which has 13311 cases (about 330 MB):

```sh
./build.sh fetch-typescript
output/bin/wirch suites/typescript/run.js
```

A whole run takes about 4 minutes with 8 processes (`-j` changes that); `-p` measures only
parse, which takes seconds, and `-f text` takes only the cases whose path has `text`. As with
test262, the failures in `suites/typescript/typescript_errors.txt` are known, the summary names
new failures and known ones that now pass, and `-u` writes the list again. The list is empty:
every file and case that does not pass is one of the 14 exceptions, where Wirch follows
ECMAScript.

```
parse: 14753 of 14759 files compile (99.96%)
run: 4774 of 4782 cases behave as tsc's JavaScript (99.83%)
exceptions, where wirch follows ECMAScript and tsc does not: 14 of 14
```

The CI in `.github/workflows/ci.yml` runs `zig build test -- cli engine static test262` on Linux
and Windows, for every push to `main` and every pull request.

## Benchmarks

`suites/bench/run.js` measures the engine, so that a change that should make it faster shows by
how much. It runs with `wirch` itself:

```sh
./build.sh bench
output/bin/wirch suites/bench/run.js                      # every group, 3 rounds
output/bin/wirch suites/bench/run.js regexp props         # some groups (--list names them)
output/bin/wirch suites/bench/run.js --base other/wirch   # against another build, in the same rounds
output/bin/wirch suites/bench/run.js --save a.json        # keep the results ...
output/bin/wirch suites/bench/run.js --compare a.json     # ... and compare with them later
./build.sh others
output/bin/wirch suites/bench/run.js --others             # also against QuickJS and quickjs-ng
```

`--others` runs Bellard's QuickJS (2026-06-04) and quickjs-ng (0.19.0, the base of Wirch) in
the same rounds, built from their sources by `./build.sh others` with the same Zig and flags
as `wirch`, into `output/bin/others/`. They run the groups of plain JavaScript and startup;
QuickJS is built as its makefile builds `qjs`, without its optional Intl and Temporal. Their
columns show each one's median and how much faster `wirch` is, and the last lines give the
geometric mean of those changes.

| Group | What it measures |
|---|---|
| `v8` | the V8 benchmark suite, version 7: Richards, DeltaBlue, Crypto, RayTrace, EarleyBoyer, RegExp, Splay, NavierStokes (scores, higher is better) |
| `micro` | quickjs-ng's `suites/engine/tests/microbench.js`: calls, arrays, strings, numbers |
| `regexp` | searches, global matches, replace, split and a sticky tokenizer on a 380 KB text |
| `props` | property reads and writes on one, four and sixteen object shapes, methods, getters |
| `builtins` | `Array.fromAsync`, `Iterator.zip` and `Iterator.zipKeyed` |
| `console` | `console.log`, and `console.Console`, which formats with `util.inspect` |
| `startup` | starting the engine and quitting |
| `transpile` | reading a 4000-line TypeScript file and a JSX file of 400 components |
| `embed` | the C API, as a program in another language calls the engine, and the cost of each call through the shim of `source/export` (`output/bin/bench-embed`) |

Each group runs in processes of its own. In the groups of `suites/bench/cases/`, each benchmark
warms up and then runs in growing batches for half a second of CPU time (`--time` changes it; on
Windows it is time on the clock). The table gives, for each benchmark, the median of the rounds
and their spread, the distance from the fastest round to the slowest against the median: a
change smaller than the spread is noise. With `--base` or `--compare` it adds the change,
positive when this build is faster, and their geometric mean for the whole run. Close other
programs while it runs; a whole run takes some minutes.

`./build.sh test -- bench` (or `build.bat test -- bench`) does it all against `origin/main` (or
the commit in `WIRCH_BENCH_BASE`): it builds this tree, and that commit in
`output/tmp/bench-base`, runs both in the same rounds and keeps the results in
`output/log/bench-linux.json` or `output/log/bench-windows.json`, with its log beside them in
`bench-linux.log` or `bench-windows.log`, so that the log of the suites stays. The step is not part of the
default run, nor of the CI, whose machines are too noisy to measure on.

## Credits

- **[QuickJS]** by Fabrice Bellard and Charlie Gordon: the engine.
- **[QuickJS-ng]** by Ben Noordhuis, Saúl Ibarra Corretgé and its contributors: the fork that
  Wirch is built on.
- **[quickts]** by Marius Andra, written for [FrameOS]: most of Wirch's TypeScript and JSX code,
  which is type erasure, enums, parameter properties and JSX. Wirch added decorators, `accessor`
  fields, namespaces that declare values, CommonJS and the automatic JSX runtime on top of it.
- **[ICU]** by the Unicode Consortium, under the Unicode license: Intl.
- **[ICU4X]** by the Unicode Consortium, under the Unicode license: the table of the Chinese
  calendar from 1900 to 2102, which follows the Purple Mountain and Hong Kong observatories.
- **The V8 benchmark suite**, version 7, by the V8 project authors and the authors named in its
  files, under the licenses in those files: `suites/bench/v8/`.

## License

MIT, as QuickJS, QuickJS-ng and quickts; see [LICENSE](LICENSE). Their copyright notices are
kept there unchanged, and the Wirch additions are Copyright (c) 2026 Elienay C. Macedo, under the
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
