# qjx

qjx is a JavaScript engine and command line built on [QuickJS-ng] 0.19.0. It adds what a
modern runtime needs, inside the engine itself:

- **TypeScript and JSX in the parser.** Types are erased as the source is parsed, so a `.ts`
  file compiles to the same bytecode as the same file without its types. Enums, namespaces
  that declare values, parameter properties and JSX (automatic and classic runtimes) emit
  code. TC39 decorators and `accessor` fields work in plain JavaScript too.
- **Intl** (ECMA-402) over ICU 79.1, loaded on first use.
- **Temporal**, with the time zones and calendars of ICU when Intl is present.
- **Bun-style output.** `console`, the inspector, error messages and stack traces print what
  Bun 1.5.0 prints, so the same script gives the same output in both.

It builds two executables:

| Executable | What it has |
|---|---|
| `qjs` | the engine, TypeScript, JSX and Temporal (UTC, fixed offsets and the ISO calendar) |
| `qjx` | all of `qjs`, plus Intl and the ICU time zones and calendars for Temporal |

## Building

qjx builds with [Zig] 0.17.1 alone. The CI builds and tests it on Linux and Windows:

```sh
zig build                                   # qjs, without Intl
zig build -Dicu=PATH/icu/source             # qjs and qjx, with Intl (ICU 79.1)
```

The executables go to `zig-out/bin`. For `qjx`, download and unpack the ICU 79.1 sources first:

```sh
curl -LO https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
tar xzf icu4c-79.1-sources.tgz
zig build -Dicu=icu/source
```

On Windows the default target uses the MSVC ABI.

## Using it

```sh
qjx app.ts                     # TypeScript, JSX, modules and JSON, chosen by the file's extension
qjx -e "print(6 * 7)"          # evaluate an expression
qjx --ts -e "let a: number = 1; print(a)"
qjx -i                         # interactive mode
qjx -c app.ts -o app.exe       # a standalone executable, with the files that app.ts imports
```

`qjx -h` lists every option. A `.js` file runs as a script when it is a valid script and as a
module otherwise, as in Bun. Timers and `setImmediate` are global, and `qjs:std`, `qjs:os`
(with `Worker`) and `qjs:bjson` are there as in QuickJS-ng.

## Embedding

The engine's C API is QuickJS-ng's. To add the rest to a context:

```c
#include "quickjs.h"
#include "quickintl.h"      /* link quickintl.c, quickintl_icu.cpp and ICU */
#include "quicktemporal.h"  /* link quicktemporal.c */

JS_AddIntrinsicIntl(ctx);
JS_AddIntrinsicTemporal(ctx, JS_GetIntlTemporalHost());
```

`JS_Eval` takes `JS_EVAL_FLAG_TYPESCRIPT`, `JS_EVAL_FLAG_JSX` and `JS_EVAL_FLAG_COMMONJS`, and
`quickts_eval_flags()` picks the first two from a file name.

For Free Pascal on Win64, `win\build-objs.bat` builds, with clang-cl, the objects that a program
links with `{$L}`. The shims in `embed/` keep those objects free of the host's own imports.

## Differences from QuickJS-ng

- Error messages are worded as in Bun, for example
  `undefined is not an object (evaluating 'u.x')`.
- Running out of memory, or making a string too long, throws a `RangeError: Out of memory`, as in
  Bun, and a script can catch it.
- A growable `SharedArrayBuffer` needs no allocator hooks: `maxByteLength` is allocated up front.
- The atom table has more names, so bytecode written by QuickJS-ng or by an older qjx must be
  compiled again.

## Tests

```sh
bun --no-install qjx/tests/run.js [qjs|qjx] [folder of the executables]
```

`qjx/tests/run.js` runs the command line tests with [Bun] 1.5.0. Bun's output for the files it
compares with is kept in `qjx/tests/bun/`, and `QJX_BUN_REFRESH=1` writes it again.

The engine tests are QuickJS-ng's, built with CMake:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target run-test262 api-test
build/api-test
build/run-test262 -c tests.conf
```

`run-test262` exits with 0 even when a test fails, so read its output: a clean run prints only
the excluded files and the summary.

The CI in `.github/workflows/ci.yml` runs all of this on Linux and Windows for every push to
`main` and every pull request.

## License

MIT, as QuickJS and QuickJS-ng; see [LICENSE](LICENSE). QuickJS is by Fabrice Bellard and
Charlie Gordon, QuickJS-ng by Ben Noordhuis, Saúl Ibarra Corretgé and its contributors, and
quickts, the TypeScript and JSX parser, by Marius Andra. ICU is under the Unicode license.

[QuickJS-ng]: https://github.com/quickjs-ng/quickjs
[Zig]: https://ziglang.org
[Bun]: https://bun.sh
