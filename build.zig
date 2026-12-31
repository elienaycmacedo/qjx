//! Wirch: the engine, its executables and its test suites, built only with Zig (0.17.1).
//! build.bat and build.sh run this with the right Zig; `zig build` works as well.
//!
//!   zig build                  wirch, the one executable (with Intl), into output/bin/
//!   zig build static           the engine as objects, to link into other programs, into output/lib/
//!   zig build qjsc             qjsc, quickjs-ng's compiler of JavaScript to bytecode or C
//!   zig build bench            wirch and bench-embed, the C API benchmark of suites/bench/
//!   zig build others           Bellard's QuickJS and quickjs-ng, for suites/bench/run.js --others
//!   zig build test             every test suite, with one log in output/log/ (see suites/run.js)
//!   zig build test -- STEP...  only these steps: cli typescript engine static test262 bench
//!   zig build test-cli         one suite: test-cli, test-typescript, test-engine, test-static,
//!                              test-test262 or test-bench
//!
//! What the build and the suites need from elsewhere is downloaded to output/tmp/ the first time
//! (source/runner/fetch.zig): ICU 79.1, test262 and the TypeScript tests, at the versions below.
//! -Dicu=PATH uses the icu/source folder of ICU 79.1 at PATH instead of downloading ICU.
//! -Djit=true builds the JIT in (source/engine/core/vm/jit.c), with MIR downloaded to output/tmp/;
//! it is still off at run time until WIRCH_JIT=1 is set (WIRCH_JIT=all compiles every function).
const std = @import("std");

const icu_url = "https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz";
const icu_sha256 = "06fa63ecb521048f8082f12ad988f6b678d90cbd88aafce24cbc94902b191d99";
const test262_url = "https://github.com/tc39/test262";
const test262_commit = "3bdf15a6e251c469fea90cc613486b84272785a7";
const typescript_url = "https://github.com/microsoft/TypeScript";
const typescript_commit = "89f33179f4362995cc4a9d523e49493f52127b31";
const mir_url = "https://github.com/vnmakarov/mir";
const mir_commit = "ed184d2b76211f07093ba4e43712a0eadab7c4a9"; // MIR 1.1.1, as tested in _studio
// The engines that `zig build others` builds for suites/bench/run.js --others.
const quickjs_url = "https://github.com/bellard/quickjs";
const quickjs_commit = "f0fd61a8dcbd85ab6cacd6fb48bef919c0bb6930"; // QuickJS 2026-06-04
const quickjs_version = "\"2026-06-04\"";
const quickjs_ng_url = "https://github.com/quickjs-ng/quickjs";
const quickjs_ng_commit = "1be9d97be830a174ac53ff64fa3d819d264c62df"; // quickjs-ng v0.19.0, Wirch's base
const typescript_paths = [_][]const u8{ "tsc/testdata/tests/cases/compiler", "tsc/testdata/tests/cases/conformance", "tsc/testdata/baselines/reference/compiler", "tsc/testdata/baselines/reference/conformance" };

const core = [_][]const u8{ "source/engine/wirch.c", "source/engine/libregexp.c", "source/engine/libunicode.c", "source/engine/dtoa.c" };
const engine = core ++ [_][]const u8{"source/chrono/quicktemporal.c"};
const runner_files = [_][]const u8{ "source/runner/qjs.c", "source/runner/libc.c", "source/runner/test262.c" };
const folders = [_][]const u8{ "source/engine", "source/syntax/ts", "source/chrono", "source/locale", "source/runner" };
const plain = [_][]const u8{ "-O2", "-w", "-fno-function-sections", "-fno-data-sections" };
const c_common = plain ++ [_][]const u8{"-std=gnu11"};
const c_windows = c_common ++ [_][]const u8{ "-D_CRT_SECURE_NO_WARNINGS", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00", "-D_NO_CRT_STDIO_INLINE" };
const c_posix = c_common ++ [_][]const u8{ "-D_GNU_SOURCE", "-Werror=implicit-function-declaration" };
const cpp = plain ++ [_][]const u8{ "-std=c++17", "-fno-exceptions", "-fno-jump-tables", "-DU_STATIC_IMPLEMENTATION", "-D_LIBCPP_NO_AUTO_LINK" };
const icu_flags = cpp ++ [_][]const u8{ "-DU_COMMON_IMPLEMENTATION", "-DU_I18N_IMPLEMENTATION", "-DUCONFIG_NO_SERVICE=1" };

/// ICU's source, downloaded by a step or given with -Dicu.
const Icu = struct { root: std.Build.LazyPath, fetch: ?*std.Build.Step };

/// MIR for -Djit=true: the step that downloads it, or null when the JIT is not built in.
var jit_fetch: ?*std.Build.Step = null;

pub fn build(b: *std.Build) void {
    // On Windows the engine uses the Microsoft C library.
    const target = b.standardTargetOptions(.{ .default_target = if (b.graph.host.result.os.tag == .windows) .{ .abi = .msvc } else .{} });
    const icu_option = b.option([]const u8, "icu", "Path of icu/source (ICU 79.1), instead of downloading ICU to output/tmp/");
    const windows = target.result.os.tag == .windows;
    const flags: []const []const u8 = if (windows) &c_windows else &c_posix;
    const version = b.fmt("\"{s}\"", .{std.mem.trim(u8, @embedFile("VERSION"), " \r\n")});
    const jit_option = b.option(bool, "jit", "Build the JIT in, with MIR (off at run time until WIRCH_JIT=1)") orelse false;

    // The tools that run on this machine during the build.
    const host_windows = b.graph.host.result.os.tag == .windows;
    const host = if (host_windows) b.resolveTargetQuery(.{ .abi = .msvc }) else b.graph.host;
    const host_flags: []const []const u8 = if (host_windows) &c_windows else &c_posix;
    const fetcher = b.addExecutable(.{ .name = "fetch", .root_module = b.createModule(.{ .root_source_file = b.path("source/runner/fetch.zig"), .target = b.graph.host, .optimize = .ReleaseSafe }) });
    const icu: Icu = if (icu_option) |path|
        .{ .root = b.graph.cwdRelativePath(path), .fetch = null }
    else
        .{ .root = b.path("output/tmp/icu-79.1/icu/source"), .fetch = fetch(b, fetcher, &.{ "archive", "output/tmp/icu-79.1", icu_url, icu_sha256 }) };
    if (jit_option) jit_fetch = fetch(b, fetcher, &.{ "git", "output/tmp/mir", mir_url, mir_commit, "c2mir" });

    // The embedded scripts become bytecode, made by a tool that runs on this machine.
    const tool = module(b, host);
    tool.addCSourceFiles(.{ .files = &engine ++ [_][]const u8{"source/runner/bytecode.c"}, .flags = host_flags });
    includes(b, tool);
    tool.addCMacro("CONFIG_VERSION", version);
    const bytecode = b.addExecutable(.{ .name = "bytecode", .root_module = tool });
    bytecode.stack_size = 8 << 20;
    const embedded = b.addWriteFiles();
    for ([_][2][]const u8{ .{ "repl", "<repl>" }, .{ "base", "wirch:base" }, .{ "console", "wirch:console" }, .{ "inspect", "wirch:inspect" } }) |s| {
        const run = b.addRunArtifact(bytecode);
        run.addFileArg(b.path(b.fmt("source/runner/{s}.js", .{s[0]})));
        run.addArg(s[1]);
        const name = b.fmt("{s}.qbc", .{s[0]});
        _ = embedded.addCopyFile(run.addOutputFileArg(name), name);
    }

    // wirch: the one executable, with Intl; it gets the platform tools (fusion, the Wirch
    // language, the agent harness) later. The engine without Intl is for embedding only, as
    // the objects of `zig build static` (WIRCH_NO_INTL in source/runner/host.h).
    const wirch = program(b, "wirch", target, flags, version, embedded.getDirectory());
    const lib = intl(b, target, icu);
    withIntl(b, wirch, flags, icu, lib);

    const out = b.addUpdateSourceFiles();
    b.getInstallStep().dependOn(&out.step);
    put(b, out, wirch);

    const qjsc = b.step("qjsc", "Build qjsc into output/bin/");
    const qjsc_out = b.addUpdateSourceFiles();
    qjsc.dependOn(&qjsc_out.step);
    put(b, qjsc_out, helper(b, "qjsc", "source/engine/qjsc.c", host, host_flags, version));

    // The C API benchmark: the engine's sources alone, as the objects of `zig build static` hold them.
    const bench = b.step("bench", "Build wirch and bench-embed, the C API benchmark of suites/bench/, into output/bin/");
    const bench_out = b.addUpdateSourceFiles();
    bench.dependOn(&bench_out.step);
    const bm = module(b, target);
    bm.addCSourceFiles(.{ .files = &core ++ [_][]const u8{ "suites/bench/embed.c", "source/export/qts_shim.c" }, .flags = flags });
    includes(b, bm);
    withJit(b, bm, flags);
    bm.addCMacro("CONFIG_VERSION", version);
    const embed = b.addExecutable(.{ .name = "bench-embed", .root_module = bm });
    waitJit(embed);
    if (windows) {
        for ([_][]const u8{ "oldnames", "advapi32" }) |name| bm.linkSystemLibrary(name, .{});
        embed.stack_size = 8 << 20;
    }
    put(b, bench_out, embed);
    put(b, bench_out, wirch);

    // What the suites run, for this machine: api-test and run-test262-core test the engine alone,
    // as quickjs-ng's own tests expect; run-test262 has Intl and Temporal, as wirch has, so that
    // test262 runs whole.
    const tools_out = b.addUpdateSourceFiles();
    // api-test runs with the 48-bit pointer check of wirch.h on, in the engine and in the test.
    const api_test = helper(b, "api-test", "suites/engine/api-test.c", host, host_flags, version);
    api_test.root_module.addCMacro("JS_CHECK_PTR48", "1");
    put(b, tools_out, api_test);
    put(b, tools_out, helper(b, "run-test262-core", "suites/test262/run-test262.c", host, host_flags, version));
    const t262 = helper(b, "run-test262", "suites/test262/run-test262.c", host, host_flags, version);
    t262.root_module.addCSourceFiles(.{ .files = &[_][]const u8{"source/chrono/quicktemporal.c"}, .flags = host_flags });
    t262.root_module.addCMacro("WIRCH_TEST262_INTL", "1");
    withIntl(b, t262, host_flags, icu, if (host.result.os.tag == target.result.os.tag and host.result.abi == target.result.abi and host.result.cpu.arch == target.result.cpu.arch) lib else intl(b, host, icu));
    put(b, tools_out, t262);
    put(b, tools_out, embed);
    tools_out.step.dependOn(&out.step);

    tests(b, fetcher, tools_out);
    staticObjects(b, target, host, host_flags, version);
    others(b, fetcher, target, host, flags, host_flags);
}

/// `zig build others`: Bellard's QuickJS and quickjs-ng, from their sources, with this Zig and
/// the same flags as Wirch's own executables, into output/bin/others/, so that
/// suites/bench/run.js --others compares the three on the same machine. Each one is built as
/// its own makefile builds qjs, without Bellard's optional Intl and Temporal.
fn others(b: *std.Build, fetcher: *std.Build.Step.Compile, target: std.Build.ResolvedTarget, host: std.Build.ResolvedTarget, flags: []const []const u8, host_flags: []const []const u8) void {
    const step = b.step("others", "Build Bellard's QuickJS and quickjs-ng into output/bin/others/, for suites/bench/run.js --others");
    const out = b.addUpdateSourceFiles();
    step.dependOn(&out.step);
    const windows = target.result.os.tag == .windows;
    // on Windows, with the MinGW ABI, which both of their libcs are written for
    const gnu = struct {
        fn of(bb: *std.Build, t: std.Build.ResolvedTarget) std.Build.ResolvedTarget {
            if (t.result.os.tag != .windows) return t;
            return bb.resolveTargetQuery(.{ .cpu_arch = t.result.cpu.arch, .os_tag = .windows, .abi = .gnu });
        }
    };
    const target_gnu = gnu.of(b, target);
    const host_gnu = gnu.of(b, host);
    const libs = [_][]const u8{ "ws2_32", "advapi32" };

    // quickjs-ng: the qjs of its CMakeLists.txt, whose REPL comes with it in gen/
    const ng_fetch = fetch(b, fetcher, &.{ "git", "output/tmp/quickjs-ng", quickjs_ng_url, quickjs_ng_commit });
    const ng_root = b.path("output/tmp/quickjs-ng");
    const ngm = module(b, target_gnu);
    ngm.addCSourceFiles(.{ .root = ng_root, .files = &.{ "qjs.c", "gen/repl.c", "gen/standalone.c", "quickjs.c", "libregexp.c", "libunicode.c", "dtoa.c", "quickjs-libc.c" }, .flags = cat(b, flags, &.{"-funsigned-char"}) });
    ngm.addIncludePath(ng_root);
    const ng = b.addExecutable(.{ .name = "qjs-quickjs-ng", .root_module = ngm });
    ng.step.dependOn(ng_fetch);

    // QuickJS: its qjsc, built for this machine, writes the REPL's C file from repl.js first
    const qf = fetch(b, fetcher, &.{ "git", "output/tmp/quickjs", quickjs_url, quickjs_commit });
    const q_root = b.path("output/tmp/quickjs");
    const q_lib = [_][]const u8{ "quickjs.c", "dtoa.c", "libregexp.c", "libunicode.c", "cutils.c", "quickjs-libc.c" };
    const q_extra = [_][]const u8{ "-fwrapv", "-DCONFIG_VERSION=" ++ quickjs_version, "-D__USE_MINGW_ANSI_STDIO" };
    const qcm = module(b, host_gnu);
    qcm.addCSourceFiles(.{ .root = q_root, .files = &(q_lib ++ [_][]const u8{"qjsc.c"}), .flags = cat(b, host_flags, &q_extra) });
    qcm.addIncludePath(q_root);
    const qjsc = b.addExecutable(.{ .name = "qjsc-quickjs", .root_module = qcm });
    qjsc.step.dependOn(qf);
    if (host.result.os.tag == .windows) for (libs) |lib| qcm.linkSystemLibrary(lib, .{});
    const gen = b.addRunArtifact(qjsc);
    gen.setCwd(q_root);
    gen.addArgs(&.{ "-s", "-c", "-o" });
    const repl = gen.addOutputFileArg("repl.c");
    gen.addArgs(&.{ "-m", "repl.js" });
    const qm = module(b, target_gnu);
    qm.addCSourceFiles(.{ .root = q_root, .files = &(q_lib ++ [_][]const u8{"qjs.c"}), .flags = cat(b, flags, &q_extra) });
    qm.addCSourceFile(.{ .file = repl, .flags = cat(b, flags, &q_extra) });
    qm.addIncludePath(q_root);
    const q = b.addExecutable(.{ .name = "qjs-quickjs", .root_module = qm });
    q.step.dependOn(qf);

    for ([_]*std.Build.Step.Compile{ ng, q }) |exe| {
        if (windows) {
            for (libs) |lib| exe.root_module.linkSystemLibrary(lib, .{});
            exe.stack_size = 8 << 20;
        }
        const ext = if (windows) ".exe" else "";
        out.addCopyFileToSource(exe.getEmittedBin(), b.fmt("output/bin/others/{s}{s}", .{ exe.name, ext }));
    }
}

/// A step that runs the fetch tool (source/runner/fetch.zig) in the root of the repository.
fn fetch(b: *std.Build, fetcher: *std.Build.Step.Compile, args: []const []const u8) *std.Build.Step {
    const run = b.addRunArtifact(fetcher);
    run.addArgs(args);
    run.setCwd(b.path("."));
    run.has_side_effects = true;
    run.stdio = .inherit;
    return &run.step;
}

/// `zig build test` and one step for each suite: wirch runs suites/run.js after the build. The
/// steps fetch-test262 and fetch-typescript download the data of those suites, and suites/run.js
/// runs them before the suites, so that only the suites that run are downloaded.
fn tests(b: *std.Build, fetcher: *std.Build.Step.Compile, built: *std.Build.Step.UpdateSourceFiles) void {
    b.step("fetch-test262", "Download test262 to output/tmp/").dependOn(fetch(b, fetcher, &.{ "git", "output/tmp/test262", test262_url, test262_commit }));
    b.step("fetch-typescript", "Download the TypeScript tests to output/tmp/").dependOn(fetch(b, fetcher, &(.{ "git", "output/tmp/typescript", typescript_url, typescript_commit } ++ typescript_paths)));
    const all = b.step("test", "Run every test suite (zig build test -- STEP... for some), with a log in output/log/");
    const all_run = driver(b, built, &.{});
    all_run.addPassthruArgs();
    all.dependOn(&all_run.step);
    for ([_][]const u8{ "cli", "typescript", "engine", "static", "test262", "bench" }) |name| {
        const one = b.step(b.fmt("test-{s}", .{name}), b.fmt("Run the {s} suite, with a log in output/log/", .{name}));
        one.dependOn(&driver(b, built, &.{name}).step);
    }
}

fn driver(b: *std.Build, built: *std.Build.Step.UpdateSourceFiles, steps: []const []const u8) *std.Build.Step.Run {
    const exe = if (b.graph.host.result.os.tag == .windows) "output/bin/wirch.exe" else "output/bin/wirch";
    const run = std.Build.Step.Run.create(b, "run suites/run.js");
    run.addFileArg(b.path(exe));
    run.addFileArg(b.path("suites/run.js"));
    run.addArgs(&.{ "--zig", b.graph.zig_exe });
    run.addArgs(steps);
    run.setCwd(b.path("."));
    run.has_side_effects = true;
    run.stdio = .inherit;
    run.step.dependOn(&built.step);
    return run;
}

/// `zig build static`: the engine (wirch.c, libregexp.c, libunicode.c, dtoa.c) as
/// objects in output/lib/, with wirch.h, for a program written in any language
/// to link. The host program supplies lre_realloc, lre_check_stack_overflow,
/// lre_check_timeout and lre_hash_key to libregexp.c: wirch.c names its own
/// wirch_lre_* here, so that the host can wrap them.
///
/// On Windows the objects need no C library to be linked: they name no default
/// library, the Win32 calls go through the thunks of qts_rt.c, and qts_shim.c and
/// qts_int128.c bring the rest. qts_coffsym then gives each COFF section symbol a
/// name of its own, for linkers that look symbols up by name, and a DLL linked
/// from the objects alone, with qts_closure.c in place of the host program,
/// checks that nothing is missing.
fn staticObjects(b: *std.Build, target: std.Build.ResolvedTarget, host: std.Build.ResolvedTarget, host_flags: []const []const u8, version: []const u8) void {
    const step = b.step("static", "Build the engine as objects into output/lib/, to link into other programs");
    const windows = target.result.os.tag == .windows;
    if (windows and target.result.abi != .msvc) {
        step.dependOn(&b.addFail("zig build static: on Windows the objects are for the Microsoft ABI, the default (-Dtarget=x86_64-windows-msvc)").step);
        return;
    }
    const ext = if (windows) ".obj" else ".o";
    const out = b.addUpdateSourceFiles();
    out.addCopyFileToSource(b.path("source/engine/wirch.h"), "output/lib/wirch.h");

    const rename = [_][]const u8{ "-Dlre_realloc=wirch_lre_realloc", "-Dlre_check_stack_overflow=wirch_lre_check_stack_overflow", "-Dlre_check_timeout=wirch_lre_check_timeout", "-Dlre_hash_key=wirch_lre_hash_key" };
    const engine_flags: []const []const u8 = if (windows)
        &(c_windows ++ [_][]const u8{ "-fms-omit-default-lib", "-include", "source/export/qts_static.h" })
    else
        &c_posix;
    const runtime_flags = plain ++ [_][]const u8{"-fms-omit-default-lib"};

    var objects: std.ArrayList(*std.Build.Step.Compile) = .empty;
    for (core) |file| {
        const is_engine = std.mem.endsWith(u8, file, "wirch.c");
        const extra: []const []const u8 = if (is_engine) &rename else &.{};
        const obj = object(b, target, file, std.mem.concat(b.graph.arena, []const u8, &.{ engine_flags, extra }) catch @panic("OOM"), version, true);
        if (is_engine and jit_fetch != null) {
            // -Djit=true: the engine with the JIT, and MIR as two more objects
            obj.root_module.addIncludePath(b.path("output/tmp/mir"));
            obj.root_module.addCMacro("WIRCH_JIT", "1");
            waitJit(obj);
        }
        objects.append(b.graph.arena, obj) catch @panic("OOM");
    }
    if (jit_fetch != null) {
        for ([_][]const u8{ "mir.c", "mir-gen.c" }) |file| {
            const obj = object(b, target, b.fmt("output/tmp/mir/{s}", .{file}), engine_flags, version, false);
            obj.root_module.addIncludePath(b.path("output/tmp/mir"));
            waitJit(obj);
            objects.append(b.graph.arena, obj) catch @panic("OOM");
        }
    }
    if (windows) {
        objects.append(b.graph.arena, object(b, target, "source/export/qts_shim.c", engine_flags, version, true)) catch @panic("OOM");
        for ([_][]const u8{ "source/export/qts_rt.c", "source/export/qts_int128.c" }) |file|
            objects.append(b.graph.arena, object(b, target, file, &runtime_flags, version, false)) catch @panic("OOM");
    }

    var copies: std.ArrayList(std.Build.LazyPath) = .empty;
    for (objects.items) |o| {
        const dest = b.fmt("output/lib/{s}{s}", .{ o.name, ext });
        out.addCopyFileToSource(o.getEmittedBin(), dest);
        copies.append(b.graph.arena, b.path(dest)) catch @panic("OOM");
    }

    if (!windows) {
        step.dependOn(&out.step);
        return;
    }

    // Unique section symbol names, in place in output/lib/.
    const tm = module(b, host);
    tm.addCSourceFile(.{ .file = b.path("source/export/qts_coffsym.c"), .flags = host_flags });
    const coffsym = b.addExecutable(.{ .name = "qts_coffsym", .root_module = tm });
    const fix = b.addRunArtifact(coffsym);
    fix.has_side_effects = true;
    fix.step.dependOn(&out.step);
    for (objects.items) |o| fix.addArg(b.fmt("output/lib/{s}{s}", .{ o.name, ext }));

    // The closure check: a DLL of the objects alone, without the C library.
    const cm = b.createModule(.{ .target = target, .optimize = .ReleaseFast, .link_libc = false, .strip = true, .stack_protector = false, .sanitize_c = .off });
    for (objects.items) |o| cm.addObjectFile(o.getEmittedBin());
    cm.addCSourceFile(.{ .file = b.path("source/export/qts_closure.c"), .flags = &runtime_flags });
    const closure = b.addLibrary(.{ .name = "closure-check", .linkage = .dynamic, .root_module = cm });
    closure.entry = .disabled;
    closure.bundle_compiler_rt = false;
    closure.bundle_ubsan_rt = false;
    _ = closure.getEmittedBin(); // without this Zig skips the link
    fix.step.dependOn(&closure.step);

    step.dependOn(&fix.step);
}

/// One object of `zig build static`.
fn object(b: *std.Build, target: std.Build.ResolvedTarget, file: []const u8, flags: []const []const u8, version: []const u8, with_includes: bool) *std.Build.Step.Compile {
    const m = b.createModule(.{ .target = target, .optimize = .ReleaseFast, .link_libc = true, .strip = true, .omit_frame_pointer = true, .sanitize_c = .off, .stack_protector = false });
    m.addCSourceFile(.{ .file = b.path(file), .flags = flags });
    if (with_includes) {
        includes(b, m);
        m.addCMacro("CONFIG_VERSION", version);
    }
    const name = std.fs.path.stem(file);
    return b.addObject(.{ .name = name, .root_module = m });
}

/// The JIT for -Djit=true: MIR's sources beside the engine, and WIRCH_JIT for wirch.c.
fn withJit(b: *std.Build, m: *std.Build.Module, flags: []const []const u8) void {
    if (jit_fetch == null) return;
    m.addCSourceFiles(.{ .root = b.path("output/tmp/mir"), .files = &.{ "mir.c", "mir-gen.c" }, .flags = flags });
    m.addIncludePath(b.path("output/tmp/mir"));
    m.addCMacro("WIRCH_JIT", "1");
}

/// The compile of an executable that has the JIT waits for MIR's download.
fn waitJit(exe: *std.Build.Step.Compile) void {
    if (jit_fetch) |step| exe.step.dependOn(step);
}

fn includes(b: *std.Build, m: *std.Build.Module) void {
    for (folders) |dir| m.addIncludePath(b.path(dir));
}

/// Copies an executable to output/bin/, with .exe where the target wants it.
fn put(b: *std.Build, out: *std.Build.Step.UpdateSourceFiles, exe: *std.Build.Step.Compile) void {
    const ext = if (exe.root_module.resolved_target.?.result.os.tag == .windows) ".exe" else "";
    out.addCopyFileToSource(exe.getEmittedBin(), b.fmt("output/bin/{s}{s}", .{ exe.name, ext }));
}

/// A program of the engine with quickjs-libc, without the Wirch command line.
fn helper(b: *std.Build, name: []const u8, file: []const u8, target: std.Build.ResolvedTarget, flags: []const []const u8, version: []const u8) *std.Build.Step.Compile {
    const m = module(b, target);
    m.addCSourceFiles(.{ .files = &core ++ [_][]const u8{ "source/engine/quickjs-libc.c", file }, .flags = flags });
    includes(b, m);
    withJit(b, m, flags);
    m.addCMacro("CONFIG_VERSION", version);
    const exe = b.addExecutable(.{ .name = name, .root_module = m });
    waitJit(exe);
    if (target.result.os.tag == .windows) {
        for ([_][]const u8{ "oldnames", "ws2_32", "advapi32" }) |lib| m.linkSystemLibrary(lib, .{});
        exe.stack_size = 8 << 20;
    }
    return exe;
}

fn module(b: *std.Build, target: std.Build.ResolvedTarget) *std.Build.Module {
    return b.createModule(.{ .target = target, .optimize = .ReleaseFast, .link_libc = true, .strip = true, .omit_frame_pointer = true, .sanitize_c = .off, .stack_protector = false });
}

fn program(b: *std.Build, name: []const u8, target: std.Build.ResolvedTarget, flags: []const []const u8, version: []const u8, embedded: std.Build.LazyPath) *std.Build.Step.Compile {
    const m = module(b, target);
    m.addCSourceFiles(.{ .files = &engine ++ &runner_files, .flags = flags });
    includes(b, m);
    withJit(b, m, flags);
    m.addEmbedPath(embedded);
    m.addCMacro("CONFIG_VERSION", version);
    const exe = b.addExecutable(.{ .name = name, .root_module = m });
    waitJit(exe);
    if (target.result.os.tag == .windows) {
        m.addWin32ResourceFile(.{ .file = b.path("source/runner/qjs.rc") });
        for ([_][]const u8{ "oldnames", "ws2_32", "user32", "shell32", "advapi32" }) |lib| m.linkSystemLibrary(lib, .{});
        exe.stack_size = 8 << 20;
    } else exe.pie = true;
    return exe;
}

/// Intl for an executable: quickintl.c and ICU, built by intl().
fn withIntl(b: *std.Build, exe: *std.Build.Step.Compile, flags: []const []const u8, icu: Icu, lib: *std.Build.Step.Compile) void {
    const m = exe.root_module;
    m.addCSourceFile(.{ .file = b.path("source/locale/quickintl.c"), .flags = flags });
    for ([_][]const u8{ "common", "i18n" }) |dir| m.addIncludePath(icu.root.path(b, dir));
    m.addCMacro("U_STATIC_IMPLEMENTATION", "1");
    // Linked as a plain file: on Windows Zig would otherwise try to build all of libc++, which it cannot do for the Microsoft ABI.
    if (m.resolved_target.?.result.os.tag == .windows) m.addObjectFile(lib.getEmittedBin()) else m.linkLibrary(lib);
    if (icu.fetch) |step| exe.step.dependOn(step);
}

/// ICU and the C++ side of Intl. This module must not see the root folder as an
/// include path: there, the file VERSION would answer for the C++ header <version>.
fn intl(b: *std.Build, target: std.Build.ResolvedTarget, icu: Icu) *std.Build.Step.Compile {
    const windows = target.result.os.tag == .windows;
    const m = module(b, target);
    m.link_libcpp = true;
    var files: std.ArrayList([]const u8) = .empty;
    var lines = std.mem.tokenizeAny(u8, @embedFile("source/locale/icu/sources.txt"), "\r\n");
    while (lines.next()) |line| files.append(b.graph.arena, line) catch @panic("OOM");
    m.addCSourceFiles(.{ .root = icu.root, .files = files.items, .flags = &icu_flags });
    m.addCSourceFile(.{ .file = b.path("source/locale/quickintl_icu.cpp"), .flags = &cpp });
    for ([_][]const u8{ "common", "i18n", "data/in" }) |dir| m.addIncludePath(icu.root.path(b, dir));
    m.addCSourceFile(.{ .file = b.path(if (windows) "source/locale/icu/data-windows.S" else "source/locale/icu/data-linux.S") });
    if (windows) {
        // The few functions of libc++ that ICU needs.
        m.addCSourceFile(.{ .file = b.path("source/locale/icu/cxx_rt.cpp"), .flags = &cpp });
    }
    const lib = b.addLibrary(.{ .name = "intl", .linkage = .static, .root_module = m });
    if (icu.fetch) |step| lib.step.dependOn(step);
    return lib;
}

/// Two lists of flags as one.
fn cat(b: *std.Build, a: []const []const u8, c: []const []const u8) []const []const u8 {
    return std.mem.concat(b.graph.arena, []const u8, &.{ a, c }) catch @panic("OOM");
}
