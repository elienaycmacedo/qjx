//! A build tool: downloads what the build and the test suites need and the repository does not
//! hold, at pinned versions, into output/tmp/. build.zig runs it before the steps that need it,
//! so that nothing has to be fetched by hand. A download that is already there is kept, so it
//! happens once per clone; deleting output/tmp/ fetches everything again.
//!
//!   fetch archive DIR URL SHA256         a .tar.gz, checked by its SHA-256 and unpacked into DIR
//!   fetch git DIR URL COMMIT [PATH...]   a checkout of COMMIT (only PATH, when given) in DIR
//!
//! It runs curl, tar and git, which Windows 10 and later and every Linux distribution ship
//! (git aside). DIR holds .wirch-fetched, with the SHA-256 or the commit, once it is complete:
//! when the pinned version changes, the old one is replaced.
const std = @import("std");
const Io = std.Io;

const marker = ".wirch-fetched";

pub fn main(init: std.process.Init) !void {
    const arena = init.arena.allocator();
    const io = init.io;
    const args = try init.minimal.args.toSlice(arena);
    if (args.len < 5) return usage();
    const kind = args[1];
    const dir = args[2];
    const source = args[3];
    const pin = args[4];
    const cwd = Io.Dir.cwd();

    // Already there, at this version.
    const path = try std.fs.path.join(arena, &.{ dir, marker });
    if (cwd.readFileAlloc(io, path, arena, .limited(256))) |have| {
        if (std.mem.eql(u8, std.mem.trim(u8, have, " \r\n"), pin)) return;
    } else |_| {}

    const parent = std.fs.path.dirname(dir) orelse ".";
    try cwd.createDirPath(io, parent);
    const part = try std.fmt.allocPrint(arena, "{s}.part", .{dir});
    cwd.deleteTree(io, part) catch {};
    try cwd.createDirPath(io, part);

    if (std.mem.eql(u8, kind, "archive")) {
        // The archive stays in output/tmp/, next to what it unpacks to.
        const file = try std.fs.path.join(arena, &.{ parent, std.fs.path.basename(source) });
        if (!try matches(io, arena, file, pin)) {
            std.log.info("downloading {s}", .{source});
            const tmp = try std.fmt.allocPrint(arena, "{s}.part", .{file});
            try run(io, &.{ "curl", "-fsSL", "--retry", "3", "-o", tmp, source });
            if (!try matches(io, arena, tmp, pin)) {
                std.log.err("{s}: the SHA-256 is not {s}", .{ source, pin });
                return error.WrongChecksum;
            }
            try cwd.rename(tmp, cwd, file, io);
        }
        std.log.info("unpacking {s} into {s}", .{ file, dir });
        try run(io, &.{ "tar", "-xzf", file, "-C", part });
    } else if (std.mem.eql(u8, kind, "git")) {
        std.log.info("fetching {s} at {s} into {s}", .{ source, pin, dir });
        try git(io, arena, part, &.{ "init", "-q" });
        try git(io, arena, part, &.{ "config", "core.autocrlf", "false" });
        try git(io, arena, part, &.{ "remote", "add", "origin", source });
        if (args.len > 5) {
            const set = try std.mem.concat(arena, []const u8, &.{ &.{ "sparse-checkout", "set" }, args[5..] });
            try git(io, arena, part, set);
        }
        try git(io, arena, part, &.{ "fetch", "-q", "--depth", "1", "--filter=blob:none", "origin", pin });
        try git(io, arena, part, &.{ "checkout", "-q", "FETCH_HEAD" });
    } else return usage();

    try cwd.writeFile(io, .{ .sub_path = try std.fs.path.join(arena, &.{ part, marker }), .data = pin });
    cwd.deleteTree(io, dir) catch {};
    try cwd.rename(part, cwd, dir, io);
}

fn usage() error{Usage} {
    std.log.err("usage: fetch archive DIR URL SHA256 | fetch git DIR URL COMMIT [PATH...]", .{});
    return error.Usage;
}

/// Whether the file exists and has this SHA-256.
fn matches(io: Io, arena: std.mem.Allocator, file: []const u8, sha256: []const u8) !bool {
    const bytes = Io.Dir.cwd().readFileAlloc(io, file, arena, .unlimited) catch return false;
    var digest: [32]u8 = undefined;
    std.crypto.hash.sha2.Sha256.hash(bytes, &digest, .{});
    const hex = std.fmt.bytesToHex(digest, .lower);
    return std.ascii.eqlIgnoreCase(&hex, sha256);
}

fn git(io: Io, arena: std.mem.Allocator, dir: []const u8, args: []const []const u8) !void {
    const argv = try std.mem.concat(arena, []const u8, &.{ &.{ "git", "-C", dir }, args });
    try run(io, argv);
}

fn run(io: Io, argv: []const []const u8) !void {
    var child = std.process.spawn(io, .{ .argv = argv }) catch |err| {
        std.log.err("could not run {s}: {t}", .{ argv[0], err });
        return err;
    };
    const term = try child.wait(io);
    if (!term.success()) {
        std.log.err("{s} failed", .{argv[0]});
        return error.CommandFailed;
    }
}
