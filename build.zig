//! QuickJX: the engine and its command line, built only with Zig (0.17.1).
//!
//!   zig build                                 qjs, without Intl
//!   zig build -Dicu=vendor/icu/source         also qjx, with Intl (ICU 79.1, see vendor/README.md)
//!   zig build suites                          api-test and run-test262, for suites/
//!   zig build suites -Dicu=vendor/icu/source  run-test262 with Intl and Temporal, for all of test262
//!   zig build qjsc                            qjsc, which makes source/engine/builtin-*.h
//!   zig build static                          the engine as objects, to link into other programs
//!   zig build bench                           bench-embed, the C API benchmark of suites/bench/
//!
//! The executables go to binary/, the objects of `zig build static` to binary/static/.
const std = @import("std");

const core = [_][]const u8{ "source/engine/quickjs.c", "source/engine/libregexp.c", "source/engine/libunicode.c", "source/engine/dtoa.c" };
const engine = core ++ [_][]const u8{"source/temporal/quicktemporal.c"};
const cli = [_][]const u8{ "source/cli/qjs.c", "source/cli/libc.c", "source/cli/test262.c" };
const folders = [_][]const u8{ "source/engine", "source/ts", "source/temporal", "source/intl", "source/cli" };
const plain = [_][]const u8{ "-O2", "-w", "-fno-function-sections", "-fno-data-sections" };
const c_common = plain ++ [_][]const u8{"-std=gnu11"};
const c_windows = c_common ++ [_][]const u8{ "-D_CRT_SECURE_NO_WARNINGS", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00", "-D_NO_CRT_STDIO_INLINE" };
const c_posix = c_common ++ [_][]const u8{ "-D_GNU_SOURCE", "-Werror=implicit-function-declaration" };
const cpp = plain ++ [_][]const u8{ "-std=c++17", "-fno-exceptions", "-fno-jump-tables", "-DU_STATIC_IMPLEMENTATION", "-D_LIBCPP_NO_AUTO_LINK" };
const icu_flags = cpp ++ [_][]const u8{ "-DU_COMMON_IMPLEMENTATION", "-DU_I18N_IMPLEMENTATION", "-DUCONFIG_NO_SERVICE=1" };

pub fn build(b: *std.Build) void {
    // On Windows the engine uses the Microsoft C library.
    const target = b.standardTargetOptions(.{ .default_target = if (b.graph.host.result.os.tag == .windows) .{ .abi = .msvc } else .{} });
    const icu = b.option([]const u8, "icu", "Path of icu/source (ICU 79.1). Without it, only qjs is built");
    const windows = target.result.os.tag == .windows;
    const flags: []const []const u8 = if (windows) &c_windows else &c_posix;
    const version = b.fmt("\"{s}\"", .{std.mem.trim(u8, @embedFile("VERSION"), " \r\n")});

    // The embedded scripts become bytecode, made by a tool that runs on this machine.
    const host_windows = b.graph.host.result.os.tag == .windows;
    const host = if (host_windows) b.resolveTargetQuery(.{ .abi = .msvc }) else b.graph.host;
    const tool = module(b, host);
    const host_flags: []const []const u8 = if (host_windows) &c_windows else &c_posix;
    tool.addCSourceFiles(.{ .files = &engine ++ [_][]const u8{"source/cli/bytecode.c"}, .flags = host_flags });
    includes(b, tool);
    tool.addCMacro("CONFIG_VERSION", version);
    const bytecode = b.addExecutable(.{ .name = "bytecode", .root_module = tool });
    bytecode.stack_size = 8 << 20;
    const embedded = b.addWriteFiles();
    for ([_][2][]const u8{ .{ "repl", "<repl>" }, .{ "base", "qjx:base" }, .{ "console", "qjx:console" }, .{ "inspect", "qjx:inspect" } }) |s| {
        const run = b.addRunArtifact(bytecode);
        run.addFileArg(b.path(b.fmt("source/cli/{s}.js", .{s[0]})));
        run.addArg(s[1]);
        const name = b.fmt("{s}.qbc", .{s[0]});
        _ = embedded.addCopyFile(run.addOutputFileArg(name), name);
    }

    const out = b.addUpdateSourceFiles();
    b.getInstallStep().dependOn(&out.step);
    const small = program(b, "qjs", target, flags, version, embedded.getDirectory());
    small.root_module.addCMacro("QJX_NO_INTL", "1");
    put(b, out, small);

    if (icu) |path| {
        const root = b.graph.cwdRelativePath(path);
        const full = program(b, "qjx", target, flags, version, embedded.getDirectory());
        full.root_module.addCSourceFile(.{ .file = b.path("source/intl/quickintl.c"), .flags = flags });
        for ([_][]const u8{ "common", "i18n" }) |dir| full.root_module.addIncludePath(root.path(b, dir));
        full.root_module.addCMacro("U_STATIC_IMPLEMENTATION", "1");
        // Linked as a plain file: on Windows Zig would otherwise try to build all of libc++, which it cannot do for the Microsoft ABI.
        const lib = intl(b, target, root);
        if (windows) full.root_module.addObjectFile(lib.getEmittedBin()) else full.root_module.linkLibrary(lib);
        put(b, out, full);
    }

    // The engine tests and the tool that makes the builtin-*.h files, for this machine.
    const suites = b.step("suites", "Build api-test and run-test262 into binary/");
    const suites_out = b.addUpdateSourceFiles();
    suites.dependOn(&suites_out.step);
    put(b, suites_out, helper(b, "api-test", "suites/quickjs/api-test.c", host, host_flags, version));
    const runner = helper(b, "run-test262", "suites/test262/run-test262.c", host, host_flags, version);
    if (icu) |path| {
        // With ICU, run-test262 has Intl and Temporal, as qjx has, so test262 can run whole.
        const root = b.graph.cwdRelativePath(path);
        const m = runner.root_module;
        m.addCSourceFiles(.{ .files = &[_][]const u8{ "source/temporal/quicktemporal.c", "source/intl/quickintl.c" }, .flags = host_flags });
        for ([_][]const u8{ "common", "i18n" }) |dir| m.addIncludePath(root.path(b, dir));
        m.addCMacro("U_STATIC_IMPLEMENTATION", "1");
        m.addCMacro("QJX_TEST262_INTL", "1");
        const lib = intl(b, host, root);
        if (host_windows) m.addObjectFile(lib.getEmittedBin()) else m.linkLibrary(lib);
    }
    put(b, suites_out, runner);
    const qjsc = b.step("qjsc", "Build qjsc into binary/");
    const qjsc_out = b.addUpdateSourceFiles();
    qjsc.dependOn(&qjsc_out.step);
    put(b, qjsc_out, helper(b, "qjsc", "source/engine/qjsc.c", host, host_flags, version));

    // The C API benchmark: the engine's sources alone, as the objects of `zig build static` hold them.
    const bench = b.step("bench", "Build bench-embed, the C API benchmark of suites/bench/, into binary/");
    const bench_out = b.addUpdateSourceFiles();
    bench.dependOn(&bench_out.step);
    const bm = module(b, target);
    bm.addCSourceFiles(.{ .files = &core ++ [_][]const u8{"suites/bench/embed.c"}, .flags = flags });
    includes(b, bm);
    bm.addCMacro("CONFIG_VERSION", version);
    const embed = b.addExecutable(.{ .name = "bench-embed", .root_module = bm });
    if (windows) {
        for ([_][]const u8{ "oldnames", "advapi32" }) |lib| bm.linkSystemLibrary(lib, .{});
        embed.stack_size = 8 << 20;
    }
    put(b, bench_out, embed);

    staticObjects(b, target, host, host_flags, version);
}

/// `zig build static`: the engine (quickjs.c, libregexp.c, libunicode.c, dtoa.c) as
/// objects in binary/static/, with quickjs.h, for a program written in any language
/// to link. The host program supplies lre_realloc, lre_check_stack_overflow,
/// lre_check_timeout and lre_hash_key to libregexp.c: quickjs.c names its own
/// qjx_lre_* here, so that the host can wrap them.
///
/// On Windows the objects need no C library to be linked: they name no default
/// library, the Win32 calls go through the thunks of qts_rt.c, and qts_shim.c and
/// qts_int128.c bring the rest. qts_coffsym then gives each COFF section symbol a
/// name of its own, for linkers that look symbols up by name, and a DLL linked
/// from the objects alone, with qts_closure.c in place of the host program,
/// checks that nothing is missing.
fn staticObjects(b: *std.Build, target: std.Build.ResolvedTarget, host: std.Build.ResolvedTarget, host_flags: []const []const u8, version: []const u8) void {
    const step = b.step("static", "Build the engine as objects into binary/static/, to link into other programs");
    const windows = target.result.os.tag == .windows;
    if (windows and target.result.abi != .msvc) {
        step.dependOn(&b.addFail("zig build static: on Windows the objects are for the Microsoft ABI, the default (-Dtarget=x86_64-windows-msvc)").step);
        return;
    }
    const ext = if (windows) ".obj" else ".o";
    const out = b.addUpdateSourceFiles();
    out.addCopyFileToSource(b.path("source/engine/quickjs.h"), "binary/static/quickjs.h");

    const rename = [_][]const u8{ "-Dlre_realloc=qjx_lre_realloc", "-Dlre_check_stack_overflow=qjx_lre_check_stack_overflow", "-Dlre_check_timeout=qjx_lre_check_timeout", "-Dlre_hash_key=qjx_lre_hash_key" };
    const engine_flags: []const []const u8 = if (windows)
        &(c_windows ++ [_][]const u8{ "-fms-omit-default-lib", "-include", "source/embed/qts_static.h" })
    else
        &c_posix;
    const runtime_flags = plain ++ [_][]const u8{"-fms-omit-default-lib"};

    var objects: std.ArrayList(*std.Build.Step.Compile) = .empty;
    for (core) |file| {
        const extra: []const []const u8 = if (std.mem.endsWith(u8, file, "quickjs.c")) &rename else &.{};
        objects.append(b.graph.arena, object(b, target, file, std.mem.concat(b.graph.arena, []const u8, &.{ engine_flags, extra }) catch @panic("OOM"), version, true)) catch @panic("OOM");
    }
    if (windows) {
        objects.append(b.graph.arena, object(b, target, "source/embed/qts_shim.c", engine_flags, version, true)) catch @panic("OOM");
        for ([_][]const u8{ "source/embed/qts_rt.c", "source/embed/qts_int128.c" }) |file|
            objects.append(b.graph.arena, object(b, target, file, &runtime_flags, version, false)) catch @panic("OOM");
    }

    var copies: std.ArrayList(std.Build.LazyPath) = .empty;
    for (objects.items) |o| {
        const dest = b.fmt("binary/static/{s}{s}", .{ o.name, ext });
        out.addCopyFileToSource(o.getEmittedBin(), dest);
        copies.append(b.graph.arena, b.path(dest)) catch @panic("OOM");
    }

    if (!windows) {
        step.dependOn(&out.step);
        return;
    }

    // Unique section symbol names, in place in binary/static/.
    const tm = module(b, host);
    tm.addCSourceFile(.{ .file = b.path("source/embed/qts_coffsym.c"), .flags = host_flags });
    const coffsym = b.addExecutable(.{ .name = "qts_coffsym", .root_module = tm });
    const fix = b.addRunArtifact(coffsym);
    fix.has_side_effects = true;
    fix.step.dependOn(&out.step);
    for (objects.items) |o| fix.addArg(b.fmt("binary/static/{s}{s}", .{ o.name, ext }));

    // The closure check: a DLL of the objects alone, without the C library.
    const cm = b.createModule(.{ .target = target, .optimize = .ReleaseFast, .link_libc = false, .strip = true, .stack_protector = false, .sanitize_c = .off });
    for (objects.items) |o| cm.addObjectFile(o.getEmittedBin());
    cm.addCSourceFile(.{ .file = b.path("source/embed/qts_closure.c"), .flags = &runtime_flags });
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

fn includes(b: *std.Build, m: *std.Build.Module) void {
    for (folders) |dir| m.addIncludePath(b.path(dir));
}

/// Copies an executable to binary/, with .exe where the target wants it.
fn put(b: *std.Build, out: *std.Build.Step.UpdateSourceFiles, exe: *std.Build.Step.Compile) void {
    const ext = if (exe.root_module.resolved_target.?.result.os.tag == .windows) ".exe" else "";
    out.addCopyFileToSource(exe.getEmittedBin(), b.fmt("binary/{s}{s}", .{ exe.name, ext }));
}

/// A program of the engine with quickjs-libc, without the QuickJX command line.
fn helper(b: *std.Build, name: []const u8, file: []const u8, target: std.Build.ResolvedTarget, flags: []const []const u8, version: []const u8) *std.Build.Step.Compile {
    const m = module(b, target);
    m.addCSourceFiles(.{ .files = &core ++ [_][]const u8{ "source/engine/quickjs-libc.c", file }, .flags = flags });
    includes(b, m);
    m.addCMacro("CONFIG_VERSION", version);
    const exe = b.addExecutable(.{ .name = name, .root_module = m });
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
    m.addCSourceFiles(.{ .files = &engine ++ &cli, .flags = flags });
    includes(b, m);
    m.addEmbedPath(embedded);
    m.addCMacro("CONFIG_VERSION", version);
    const exe = b.addExecutable(.{ .name = name, .root_module = m });
    if (target.result.os.tag == .windows) {
        m.addWin32ResourceFile(.{ .file = b.path("source/cli/qjs.rc") });
        for ([_][]const u8{ "oldnames", "ws2_32", "user32", "shell32", "advapi32" }) |lib| m.linkSystemLibrary(lib, .{});
        exe.stack_size = 8 << 20;
    } else exe.pie = true;
    return exe;
}

/// ICU and the C++ side of Intl. This module must not see the root folder as an
/// include path: there, the file VERSION would answer for the C++ header <version>.
fn intl(b: *std.Build, target: std.Build.ResolvedTarget, icu: std.Build.LazyPath) *std.Build.Step.Compile {
    const windows = target.result.os.tag == .windows;
    const m = module(b, target);
    m.link_libcpp = true;
    var files: std.ArrayList([]const u8) = .empty;
    var lines = std.mem.tokenizeAny(u8, @embedFile("source/intl/icu/sources.txt"), "\r\n");
    while (lines.next()) |line| files.append(b.graph.arena, line) catch @panic("OOM");
    m.addCSourceFiles(.{ .root = icu, .files = files.items, .flags = &icu_flags });
    m.addCSourceFile(.{ .file = b.path("source/intl/quickintl_icu.cpp"), .flags = &cpp });
    for ([_][]const u8{ "common", "i18n", "data/in" }) |dir| m.addIncludePath(icu.path(b, dir));
    m.addCSourceFile(.{ .file = b.path(if (windows) "source/intl/icu/data-windows.S" else "source/intl/icu/data-linux.S") });
    if (windows) {
        // The few functions of libc++ that ICU needs.
        m.addCSourceFile(.{ .file = b.path("source/intl/icu/cxx_rt.cpp"), .flags = &cpp });
    }
    return b.addLibrary(.{ .name = "intl", .linkage = .static, .root_module = m });
}
