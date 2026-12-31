/*
 * QuickJS Javascript Engine
 *
 * Copyright (c) 2017-2026 Fabrice Bellard
 * Copyright (c) 2017-2025 Charlie Gordon
 * Copyright (c) 2023-2026 Ben Noordhuis
 * Copyright (c) 2023-2026 Saúl Ibarra Corretgé
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

/*
 * The engine is one compilation unit, kept as parts in core/ so each can be read and
 * changed on its own: wirch.c includes them in order, and building wirch.c is the same
 * as building the file they were cut from. Every static function stays static and the
 * compiler sees the same code, so nothing changes in speed. A part does not compile on
 * its own, and new code goes into the part where it belongs, in the order it needs.
 *
 *   base/      internal types, memory, runtime and context, atoms, classes, strings,
 *              ropes, shapes, garbage collection and errors
 *   object/    objects, property caches, property reads, writes and definitions,
 *              conversions, operators, arguments, iterators and closures
 *   vm/        the interpreter, calls, async functions and generators
 *   compiler/  lexer, parser, modules, scopes, optimization, bytecode and eval
 *   builtins/  the built-in objects, one part each, and Node-API
 */

#include "core/base/prelude.c"
#include "core/base/memory.c"
#include "core/base/runtime.c"
#include "core/base/context.c"
#include "core/base/atoms.c"
#include "core/base/classes.c"
#include "core/base/strings.c"
#include "core/base/ropes.c"
#include "core/base/shapes.c"
#include "core/object/create.c"
#include "core/object/caches.c"
#include "core/base/gc.c"
#include "core/base/errors.c"
#include "core/object/get.c"
#include "core/object/set.c"
#include "core/object/define.c"
#include "core/object/globals.c"
#include "core/object/bigint.c"
#include "core/object/to-number.c"
#include "core/object/to-string.c"
#include "core/object/operators.c"
#include "core/object/arguments.c"
#include "core/object/iterators.c"
#include "core/object/closures.c"
#include "core/vm/interpreter.c"
#include "core/vm/call.c"
#include "core/vm/async.c"
#ifdef WIRCH_JIT
#include "core/vm/jit.c"
#endif
#include "core/compiler/lexer.c"
#ifndef QJS_DISABLE_PARSER

#include "core/compiler/emit.c"
#include "core/compiler/literals.c"
#include "core/compiler/lvalues.c"
#include "core/compiler/expressions.c"
#include "core/compiler/statements.c"
#endif // QJS_DISABLE_PARSER

#include "core/compiler/modules.c"
#include "core/compiler/module-link.c"
#include "core/compiler/module-parse.c"
#include "core/compiler/dump.c"
#ifndef QJS_DISABLE_PARSER

#include "core/compiler/scopes.c"
#include "core/compiler/optimize.c"
#include "core/compiler/labels.c"
#include "core/compiler/stack-size.c"
#endif // QJS_DISABLE_PARSER

#include "core/compiler/functions.c"
#include "core/compiler/eval.c"
#include "core/compiler/bytecode-write.c"
#include "core/compiler/bytecode-read.c"
#include "core/builtins/setup.c"
#include "core/builtins/object.c"
#include "core/builtins/function.c"
#include "core/builtins/error.c"
#include "core/builtins/array.c"
#include "core/builtins/iterator.c"
#include "core/builtins/number.c"
#include "core/builtins/string.c"
#include "core/builtins/math.c"
#include "core/builtins/regexp.c"
#include "core/builtins/json.c"
#include "core/builtins/reflect.c"
#include "core/builtins/proxy.c"
#include "core/builtins/symbol.c"
#include "core/builtins/map.c"
#include "core/builtins/disposable.c"
#include "core/builtins/promise.c"
#include "core/builtins/uri.c"
#include "core/builtins/date.c"
#include "core/builtins/bigint.c"
#include "core/builtins/intrinsics.c"
#include "core/builtins/array-buffer.c"
#include "core/builtins/typed-array.c"
#include "core/builtins/dataview.c"
#include "core/builtins/atomics.c"
#include "core/builtins/weakref.c"
#include "core/builtins/shadow-realm.c"
#include "core/builtins/callsite.c"
#include "core/builtins/dom-exception.c"
#include "core/builtins/base64.c"
#include "core/builtins/node-api.c"
