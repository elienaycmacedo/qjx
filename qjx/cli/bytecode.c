/* Used only by the build: compiles an embedded .js and writes its bytecode, without the source. bytecode input.js name output */
#include <stdio.h>
#include <stdlib.h>
#include "quickjs.h"
int main(int argc, char **argv)
{
    JSRuntime *rt = JS_NewRuntime(); JSContext *ctx = JS_NewContext(rt); FILE *f; char *s; uint8_t *out; size_t n, m; JSValue v;
    if (argc < 4 || !(f = fopen(argv[1], "rb"))) return fprintf(stderr, "bytecode: could not read the input\n"), 1;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f); s = malloc(n + 1); n = fread(s, 1, n, f); s[n] = 0; fclose(f);
    v = JS_Eval(ctx, s, n, argv[2], JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) { JSValue e = JS_GetException(ctx), t = JS_GetPropertyStr(ctx, e, "stack"); return fprintf(stderr, "%s: %s\n%s", argv[1], JS_ToCString(ctx, e), JS_ToCString(ctx, t)), 1; }
    out = JS_WriteObject(ctx, &m, v, JS_WRITE_OBJ_BYTECODE | JS_WRITE_OBJ_STRIP_SOURCE);
    if (!out || !(f = fopen(argv[3], "wb")) || fwrite(out, 1, m, f) != m || fclose(f)) return fprintf(stderr, "bytecode: could not write the output\n"), 1;
    return 0;
}
