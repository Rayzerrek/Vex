const std = @import("std");
const binding = @import("api.zig");
const c = binding.c;
const status = @import("program_status.zig");
const terminal_mod = @import("terminal.zig");
const Terminal = terminal_mod.Terminal;
const CellWidth = terminal_mod.CellWidth;
const MouseTrackingMode = terminal_mod.MouseTrackingMode;
const MouseFormat = terminal_mod.MouseFormat;
const url_detector = @import("url_detector.zig");

test "plain URLs resolve every wrapped cell after reflow and cached row reuse" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    const url = "https://example.com/a/long/path?q=wrapping&lang=pl";
    try terminal.resize(12, 12, 8, 16);
    try terminal.feedOutput("See (" ++ url ++ ").");
    var buffer: [2048]u8 = undefined;
    for ([_]u16{ 12, 20, 80, 16 }) |columns| {
        try terminal.resize(columns, 12, 8, 16);
        terminal.scrollToTop();
        // Dirty an unrelated row so the next read also exercises cached rows.
        for (0..2) |pass| {
            if (pass == 1) try terminal.feedOutput("\x1b[12;1Hx");
            const frame = try terminal.readFrame();
            for (0..url.len) |index| {
                const pos = 5 + index;
                const row: u16 = @intCast(pos / columns);
                const col: u16 = @intCast(pos % columns);
                const match = url_detector.findLinkInFrameRow(frame, row, col, &buffer) orelse {
                    std.debug.print("missing URL: columns={d} pass={d} row={d} col={d} wraps={any}\n", .{ columns, pass, row, col, frame.row_wraps.items });
                    return error.MissingWrappedUrl;
                };
                try std.testing.expectEqualStrings(url, buffer[0..match.url_len]);
                const end = 5 + url.len - 1;
                const expected: url_detector.LinkSpan = .{
                    .start_row = 0,
                    .start_col = 5,
                    .end_row = @intCast(end / columns),
                    .end_col = @intCast(end % columns),
                };
                try std.testing.expectEqual(expected, match.span);
                try std.testing.expectEqual(expected, url_detector.findLinkInFrameRow(frame, row, col, null).?.span);
            }
            const after = 5 + url.len;
            try std.testing.expect(url_detector.findLinkInFrameRow(frame, @intCast(after / columns), @intCast(after % columns), null) == null);
            try std.testing.expect(url_detector.findLinkInFrameRow(frame, 0, 4, null) == null);
            try std.testing.expect(url_detector.findLinkInFrameRow(frame, 0, 5, buffer[0..4]) == null);
        }
    }
}

test "URL detection respects hard newlines and wide glyph wrap spacers" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var buffer: [2048]u8 = undefined;
    try terminal.resize(20, 6, 8, 16);
    try terminal.feedOutput("https://example.com/\r\nnot-part-of-the-url");
    var frame = try terminal.readFrame();
    const hard = url_detector.findLinkInFrameRow(frame, 0, 0, &buffer).?;
    try std.testing.expectEqualStrings("https://example.com/", buffer[0..hard.url_len]);
    try std.testing.expect(url_detector.findLinkInFrameRow(frame, 1, 0, null) == null);

    try terminal.feedOutput("\x1b[2J\x1b[Hhttps://example.com/界/path");
    frame = try terminal.readFrame();
    for ([_]u16{ 0, 1 }) |column| {
        const wide = url_detector.findLinkInFrameRow(frame, 1, column, &buffer).?;
        try std.testing.expectEqualStrings("https://example.com/界/path", buffer[0..wide.url_len]);
    }
}

test "wrapped www URLs normalize and clipped logical lines do not open partial URLs" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(10, 4, 8, 16);
    try terminal.feedOutput("www.example.com/long/path");
    var buffer: [2048]u8 = undefined;
    const match = url_detector.findLinkInFrameRow(try terminal.readFrame(), 2, 0, &buffer).?;
    try std.testing.expectEqualStrings("https://www.example.com/long/path", buffer[0..match.url_len]);
    try terminal.feedOutput("/more/more/more/more/more/more/more");
    try std.testing.expect(url_detector.findLinkInFrameRow(try terminal.readFrame(), 0, 0, &buffer) == null);
    terminal.scrollToTop();
    try std.testing.expect(url_detector.findLinkInFrameRow(try terminal.readFrame(), 0, 0, &buffer) == null);
}

test "Kitty graphics storage is bounded and filesystem media are disabled" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var limit: u64 = 1;
    try binding.checkResult(api.terminal_get(terminal.handle, c.GHOSTTY_TERMINAL_DATA_KITTY_IMAGE_STORAGE_LIMIT, &limit));
    try std.testing.expectEqual(terminal_mod.kitty.storage_limit, limit);
    for ([_]c.GhosttyTerminalData{ c.GHOSTTY_TERMINAL_DATA_KITTY_IMAGE_MEDIUM_FILE, c.GHOSTTY_TERMINAL_DATA_KITTY_IMAGE_MEDIUM_SHARED_MEM }) |kind| {
        var enabled = true;
        try binding.checkResult(api.terminal_get(terminal.handle, kind, &enabled));
        try std.testing.expect(!enabled);
    }
}

test "Kitty direct RGB chunks survive every feed boundary and deletion releases the image" {
    const api = try binding.Api.load();
    // Two RGB pixels, split into independent base64 chunks as specified by Kitty.
    const bytes = "\x1b_Ga=t,f=24,s=2,v=1,i=42,m=1;/wAA\x1b\\\x1b_Gm=0;AP8A\x1b\\";
    for (0..bytes.len + 1) |split| {
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        const limit: u64 = 1024 * 1024;
        try binding.checkResult(api.terminal_set(terminal.handle, c.GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &limit));
        try terminal.feedOutput(bytes[0..split]);
        try terminal.feedOutput(bytes[split..]);
        var graphics: c.GhosttyKittyGraphics = null;
        try binding.checkResult(api.terminal_get(terminal.handle, c.GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, @ptrCast(&graphics)));
        const image = api.kitty_graphics_image(graphics, 42) orelse return error.MissingKittyImage;
        var width: u32 = 0;
        var height: u32 = 0;
        var pixels: c.GhosttyString = .{ .ptr = null, .len = 0 };
        try binding.checkResult(api.kitty_graphics_image_get(image, c.GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &width));
        try binding.checkResult(api.kitty_graphics_image_get(image, c.GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &height));
        try binding.checkResult(api.kitty_graphics_image_get(image, c.GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &pixels));
        try std.testing.expectEqual(@as(u32, 2), width);
        try std.testing.expectEqual(@as(u32, 1), height);
        try std.testing.expectEqualSlices(u8, &.{ 255, 0, 0, 0, 255, 0 }, pixels.ptr[0..pixels.len]);
        // Uppercase I deletes both placements and the underlying image data.
        try terminal.feedOutput("\x1b_Ga=d,d=I,i=42\x1b\\");
        try binding.checkResult(api.terminal_get(terminal.handle, c.GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, @ptrCast(&graphics)));
        try std.testing.expect(api.kitty_graphics_image(graphics, 42) == null);
        try terminal.feedOutput("after-image");
        try std.testing.expect(try terminal.containsViewportText("after-image"));
    }
}

test "Kitty snapshots reuse pixels, replace same-sized images, isolate screens and delete owned data" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 5, 9, 17);
    try terminal.feedOutput("\x1b_Ga=T,f=24,s=2,v=1,i=42,c=2,r=1;/wAAAP8A\x1b\\");
    const frame = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.placements.items.len);
    try std.testing.expectEqualSlices(u8, &.{ 255, 0, 0, 255, 0, 255, 0, 255 }, frame.graphics.images.items[0].rgba);
    const generation = frame.graphics.images.items[0].generation;
    const pixels = frame.graphics.images.items[0].rgba.ptr;
    try terminal.feedOutput("text-only-update");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.images.items.len);
    try std.testing.expectEqual(generation, frame.graphics.images.items[0].generation);
    try std.testing.expectEqual(pixels, frame.graphics.images.items[0].rgba.ptr);
    try terminal.feedOutput("\x1b_Ga=T,f=24,s=2,v=1,i=42,c=2,r=1;AAAA////\x1b\\");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.images.items.len);
    try std.testing.expect(frame.graphics.images.items[0].generation != generation);
    try std.testing.expectEqualSlices(u8, &.{ 0, 0, 0, 255, 255, 255, 255, 255 }, frame.graphics.images.items[0].rgba);
    try terminal.feedOutput("\x1b[?1049h");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 0), frame.graphics.placements.items.len);
    try std.testing.expectEqual(@as(usize, 0), frame.graphics.images.items.len);
    try terminal.feedOutput("\x1b[?1049l");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.placements.items.len);
    try terminal.feedOutput("\x1b_Ga=d,d=I,i=42\x1b\\");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 0), frame.graphics.images.items.len);
}

test "Kitty snapshots preserve cropping offsets and z-order and follow viewport scrolling" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 5, 9, 17);
    try terminal.feedOutput("\x1b_Ga=T,f=24,s=2,v=1,i=42,x=1,w=1,c=2,r=1,X=2,Y=3,z=-1,C=1;/wAAAP8A\x1b\\");
    const frame = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.placements.items.len);
    const placement = frame.graphics.placements.items[0];
    try std.testing.expectEqual(@as(i32, -1), placement.z);
    try std.testing.expectEqual(@as(u32, 1), placement.source_x);
    try std.testing.expectEqual(@as(u32, 1), placement.source_width);
    try std.testing.expectEqual(@as(u32, 2), placement.x_offset);
    try std.testing.expectEqual(@as(u32, 3), placement.y_offset);
    try terminal.feedOutput("\r\n1\r\n2\r\n3\r\n4\r\n5\r\n6");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 0), frame.graphics.placements.items.len);
    terminal.scrollToTop();
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.placements.items.len);
    try std.testing.expectEqual(placement.generation, frame.graphics.placements.items[0].generation);
}

test "Kitty snapshot cache admits replacements after reaching its entry limit" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 5, 9, 17);
    var buffer: [128]u8 = undefined;
    for (1..129) |id| {
        try terminal.feedOutput(try std.fmt.bufPrint(&buffer, "\x1b_Ga=T,f=24,s=1,v=1,i={d},c=1,r=1,C=1;/wAA\x1b\\", .{id}));
    }
    const frame = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 128), frame.graphics.images.items.len);
    try terminal.feedOutput("\x1b_Ga=d,d=A\x1b\\\x1b_Ga=T,f=24,s=1,v=1,i=129,c=1,r=1,C=1;AP8A\x1b\\");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.images.items.len);
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.placements.items.len);
    try std.testing.expectEqualSlices(u8, &.{ 0, 255, 0, 255 }, frame.graphics.images.items[0].rgba);
}

test "Kitty snapshot allocation failures release partial images and placements" {
    const api = try binding.Api.load();
    try std.testing.checkAllAllocationFailures(std.testing.allocator, struct {
        fn run(allocator: std.mem.Allocator, loaded: *const binding.Api) !void {
            var terminal = try Terminal.init(allocator, loaded);
            defer terminal.deinit();
            try terminal.resize(40, 5, 9, 17);
            try terminal.feedOutput("\x1b_Ga=T,f=24,s=2,v=1,i=42,c=2,r=1;/wAAAP8A\x1b\\");
            _ = try terminal.readFrame();
            try terminal.feedOutput("\x1b_Ga=T,f=24,s=2,v=1,i=43,c=2,r=1;AAAA////\x1b\\");
            _ = try terminal.readFrame();
        }
    }.run, .{&api});
}

test "Kitty PNG decodes through WIC with straight alpha and malformed data stays harmless" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 5, 9, 17);
    try terminal.feedOutput("\x1b_Ga=T,f=100,i=71,c=1,r=1;iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DQAAAEgQGALFXOsAAAAABJRU5ErkJggg==\x1b\\");
    const frame = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.images.items.len);
    try std.testing.expectEqualSlices(u8, &.{ 255, 0, 0, 128 }, frame.graphics.images.items[0].rgba);
    try terminal.feedOutput("\x1b_Ga=T,f=100,i=72;bm90LWEtcG5n\x1b\\after-bad-png");
    _ = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.images.items.len);
    try std.testing.expect(try terminal.containsViewportText("after-bad-png"));
}

test "pinned sized structs and UTF-8/color/wide cells match the actual DLL" {
    try std.testing.expectEqual(@as(usize, 16), @sizeOf(c.GhosttyStyle));
    try std.testing.expectEqual(@as(usize, 24), @sizeOf(c.GhosttyBuffer));
    try std.testing.expectEqual(@as(usize, 3), @sizeOf(c.GhosttyColorRgb));
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b[31mA\x1b[0mż界");
    const frame = try terminal.readFrame();
    try std.testing.expectEqualStrings("A", frame.cellText(frame.cells.items[0]));
    try std.testing.expectEqual(@as(u32, 0xff5a5a), frame.cells.items[0].style.foreground);
    try std.testing.expectEqualStrings("ż", frame.cellText(frame.cells.items[1]));
    try std.testing.expectEqualStrings("界", frame.cellText(frame.cells.items[2]));
    try std.testing.expectEqual(CellWidth.wide, frame.cells.items[2].width);
    try std.testing.expectEqual(CellWidth.tail, frame.cells.items[3].width);
    try terminal.resize(120, 40, 9, 17);
    try std.testing.expectEqual(@as(u16, 120), (try terminal.readFrame()).columns);
    try std.testing.expectError(error.InvalidTerminalSize, terminal.resize(0, 0, 0, 0));
}

test "terminal instances isolate output and clean snapshots retain generation and storage" {
    const api = try binding.Api.load();
    var first = try Terminal.init(std.testing.allocator, &api);
    defer first.deinit();
    var second = try Terminal.init(std.testing.allocator, &api);
    defer second.deinit();
    try first.feedOutput("ONLY_FIRST");
    try second.feedOutput("ONLY_SECOND");
    try std.testing.expect(try first.containsViewportText("ONLY_FIRST"));
    try std.testing.expect(!try first.containsViewportText("ONLY_SECOND"));
    try std.testing.expect(try second.containsViewportText("ONLY_SECOND"));
    const frame = try first.readFrame();
    const generation = frame.generation;
    const storage = frame.cells.items.ptr;
    _ = try first.readFrame();
    try std.testing.expectEqual(generation, frame.generation);
    try std.testing.expectEqual(storage, frame.cells.items.ptr);
}

test "alternate screen, scrollback, cursor keys and split UTF-8 retain terminal semantics" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("MARKER\xc5");
    try terminal.feedOutput("\xbc");
    try std.testing.expect(try terminal.containsViewportText("MARKERż"));
    try terminal.feedOutput("\x1b[?1049hALT");
    try std.testing.expect(!try terminal.containsViewportText("MARKER"));
    try terminal.feedOutput("\x1b[?1049l");
    try std.testing.expect(try terminal.containsViewportText("MARKER"));
    for (0..80) |_| try terminal.feedOutput("\r\nnext");
    try std.testing.expect(!try terminal.containsViewportText("MARKER"));
    terminal.scroll(-1000);
    try std.testing.expect(try terminal.containsViewportText("MARKER"));
    var bytes: [64]u8 = undefined;
    const normal = try terminal.encodeKey(0x26, 0, &bytes) orelse return error.MissingEncodedKey;
    try std.testing.expectEqualStrings("\x1b[A", normal);
    try terminal.feedOutput("\x1b[?1h");
    const application = try terminal.encodeKey(0x26, 0, &bytes) orelse return error.MissingEncodedKey;
    try std.testing.expectEqualStrings("\x1bOA", application);
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKey('A', 0, &bytes));
}

const TestReply = struct {
    bytes: [64]u8 = undefined,
    length: usize = 0,
    fn write(context: *anyopaque, bytes: []const u8) !void {
        const self: *TestReply = @ptrCast(@alignCast(context));
        if (bytes.len > self.bytes.len) return error.TestReplyOverflow;
        @memcpy(self.bytes[0..bytes.len], bytes);
        self.length = bytes.len;
    }
    fn reject(_: *anyopaque, _: []const u8) !void {
        return error.TestPtyWriteFailure;
    }
};

test "PTY reply callback targets its own terminal and propagates sink errors" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var reply: TestReply = .{};
    try terminal.attachResponseSink(.{ .context = &reply, .write = TestReply.write });
    try terminal.feedOutput("\x1b[6n");
    try std.testing.expectEqualStrings("\x1b[1;1R", reply.bytes[0..reply.length]);
    try terminal.attachResponseSink(.{ .context = &reply, .write = TestReply.reject });
    try std.testing.expectError(error.TestPtyWriteFailure, terminal.feedOutput("\x1b[6n"));
    try std.testing.expectError(error.TestPtyWriteFailure, terminal.resize(90, 30, 8, 16));
}

test "color scheme queries and subscribed changes follow the host mode per pane" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var other = try Terminal.init(std.testing.allocator, &api);
    defer other.deinit();
    var replies: StatusReplyLog = .{};
    defer replies.bytes.deinit(std.testing.allocator);
    var other_replies: StatusReplyLog = .{};
    defer other_replies.bytes.deinit(std.testing.allocator);
    try terminal.attachResponseSink(.{ .context = &replies, .write = StatusReplyLog.write });
    try other.attachResponseSink(.{ .context = &other_replies, .write = StatusReplyLog.write });
    try terminal.setColorScheme(false);
    try std.testing.expectEqualStrings("", replies.bytes.items);
    const query = "\x1b[?2031$p\x1b[?996n";
    for (query) |byte| try terminal.feedOutput(&.{byte});
    try std.testing.expectEqualStrings("\x1b[?2031;2$y\x1b[?997;2n", replies.bytes.items);
    replies.bytes.clearRetainingCapacity();
    for ("\x1b[?2031h") |byte| try terminal.feedOutput(&.{byte});
    // A colorscheme change is meaningful even when a TUI is on the alternate screen.
    try terminal.feedOutput("\x1b[?1049h");
    try terminal.setColorScheme(true);
    try terminal.setColorScheme(true);
    try terminal.setColorScheme(false);
    try std.testing.expectEqualStrings("\x1b[?997;1n\x1b[?997;2n", replies.bytes.items);
    try std.testing.expectEqualStrings("", other_replies.bytes.items);
    try other.feedOutput("\x1b[?996n");
    try std.testing.expectEqualStrings("\x1b[?997;1n", other_replies.bytes.items);
    replies.bytes.clearRetainingCapacity();
    try terminal.feedOutput("\x1b[?2031l");
    try terminal.setColorScheme(true);
    try std.testing.expectEqualStrings("", replies.bytes.items);
    try terminal.feedOutput("\x1b[?2031h\x1bc");
    try terminal.setColorScheme(false);
    try std.testing.expectEqualStrings("", replies.bytes.items);
    try terminal.feedOutput("\x1b[?996n");
    try std.testing.expectEqualStrings("\x1b[?997;2n", replies.bytes.items);
}

test "subscribed applications can re-query the updated background after a scheme notification" {
    const themes = @import("../workspace/terminal_theme.zig");
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var replies: StatusReplyLog = .{};
    defer replies.bytes.deinit(std.testing.allocator);
    try terminal.attachResponseSink(.{ .context = &replies, .write = StatusReplyLog.write });
    try terminal.feedOutput("\x1b[?2031h");
    for ([_]bool{ false, true, false }) |dark| {
        const theme = themes.themes[if (dark) themes.default_dark_index else themes.default_light_index];
        const background: u32 = if (dark) 0x111111 else 0xffffff;
        try terminal.applyPalette(theme.foreground, background, theme.cursor, &theme.ansi);
        try terminal.setColorScheme(dark);
        try std.testing.expectEqualStrings(if (dark) "\x1b[?997;1n" else "\x1b[?997;2n", replies.bytes.items);
        replies.bytes.clearRetainingCapacity();
        try terminal.feedOutput("\x1b]11;?\x1b\\");
        try std.testing.expectEqualStrings(if (dark) "\x1b]11;rgb:1111/1111/1111\x1b\\" else "\x1b]11;rgb:ffff/ffff/ffff\x1b\\", replies.bytes.items);
        replies.bytes.clearRetainingCapacity();
    }
}

test "color scheme notification failures reach the caller" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var reply: TestReply = .{};
    try terminal.attachResponseSink(.{ .context = &reply, .write = TestReply.reject });
    try terminal.feedOutput("\x1b[?2031h");
    try std.testing.expectError(error.TestPtyWriteFailure, terminal.setColorScheme(false));
}

fn checkFrameAllocationFailures(allocator: std.mem.Allocator, api: *const binding.Api) !void {
    var terminal = try Terminal.init(allocator, api);
    defer terminal.deinit();
    try terminal.feedOutput("unicode: ż界\x1b[31mred\x1b[0m");
    _ = try terminal.readFrame();
    try std.testing.expect(try terminal.containsViewportText("unicode"));
    try terminal.feedOutput("\r\nmore");
    _ = try terminal.readFrame();
}

test "all Zig frame allocation failures free native owners and snapshot buffers" {
    const api = try binding.Api.load();
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkFrameAllocationFailures, .{&api});
}

test "viewport text keeps blank-cell gaps and row boundaries, including overlapping prefixes" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("AAAB\x1b[2CC\r\nXYZ");
    try std.testing.expect(try terminal.containsViewportText("AAB"));
    try std.testing.expect(try terminal.containsViewportText("B  C"));
    try std.testing.expect(!try terminal.containsViewportText("BC"));
    try std.testing.expect(!try terminal.containsViewportText("CXYZ"));
}

test "long combining graphemes grow owned buffers without truncation" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var input: [129]u8 = undefined;
    input[0] = 'e';
    for (0..64) |index| {
        input[1 + index * 2] = 0xcc;
        input[2 + index * 2] = 0x81;
    }
    try terminal.feedOutput(&input);
    const frame = try terminal.readFrame();
    try std.testing.expectEqualStrings(&input, frame.cellText(frame.cells.items[0]));
    try std.testing.expect(terminal.grapheme.capacity >= input.len);
}

test "OSC 7 borrowed directory reports survive every UTF-8/terminator chunk boundary" {
    const api = try binding.Api.load();
    for ([_][]const u8{ "\x07", "\x1b\\" }) |terminator| {
        const report = "file:///C:/My%20files/%C5%BB%C3%B3%C5%82%C4%87";
        const bytes = try std.mem.concat(std.testing.allocator, u8, &.{ "\x1b]7;", report, terminator });
        defer std.testing.allocator.free(bytes);
        for (1..bytes.len) |split| {
            var terminal = try Terminal.init(std.testing.allocator, &api);
            defer terminal.deinit();
            try terminal.feedOutput(bytes[0..split]);
            try terminal.feedOutput(bytes[split..]);
            try std.testing.expectEqualStrings(report, try terminal.reportedDirectory());
        }
    }
}

test "shell markers preserve the actual DLL prompt grid and never surface status over explicit reports" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    const bytes = "prompt> \x1b]133;A\x07\x1b]133;C\x07\x1b]133;D;7\x07\x1b]133;A\x07";
    for (bytes) |byte| try terminal.feedOutput(&.{byte});
    try std.testing.expect(try terminal.containsViewportText("prompt> "));
    try std.testing.expectEqual(@as(u16, 8), (try terminal.readFrame()).cursor.column);
    try std.testing.expectEqual(.none, terminal.program_status.programStatus().state);
    try terminal.feedOutput("\x1b]9;4;1;30\x07");
    try std.testing.expectEqual(.none, terminal.program_status.programStatus().state);
    try terminal.feedOutput("\x1b]7501;state=blocked:kind=auth\x07\x1b]9;4;1;90\x07");
    try std.testing.expectEqual(@as(?status.ProgramStatusKind, .auth), terminal.program_status.programStatus().kind);
}

const StatusReplyLog = struct {
    bytes: std.ArrayList(u8) = .empty,
    fn write(context: *anyopaque, bytes: []const u8) !void {
        const self: *@This() = @ptrCast(@alignCast(context));
        try self.bytes.appendSlice(std.testing.allocator, bytes);
    }
};

test "OSC 7501 real DLL transport preserves text, reply order and pane isolation at every boundary" {
    const api = try binding.Api.load();
    for ([_][]const u8{ "\x07", "\x1b\\" }) |terminator| {
        const bytes = try std.mem.concat(std.testing.allocator, u8, &.{ "before\x1b]7501;state=working:progress=42", terminator, "after\x1b]7501;?", terminator, "\x1b[6n" });
        defer std.testing.allocator.free(bytes);
        for (0..bytes.len + 1) |split| {
            var terminal = try Terminal.init(std.testing.allocator, &api);
            defer terminal.deinit();
            var other = try Terminal.init(std.testing.allocator, &api);
            defer other.deinit();
            var replies: StatusReplyLog = .{};
            defer replies.bytes.deinit(std.testing.allocator);
            try terminal.attachResponseSink(.{ .context = &replies, .write = StatusReplyLog.write });
            try terminal.feedOutput(bytes[0..split]);
            try terminal.feedOutput(bytes[split..]);
            try std.testing.expectEqual(.working, terminal.program_status.programStatus().state);
            try std.testing.expectEqual(@as(?u8, 42), terminal.program_status.programStatus().progress);
            try std.testing.expectEqual(.none, other.program_status.programStatus().state);
            try std.testing.expectEqualStrings("\x1b]7501;?\x1b\\\x1b[1;12R", replies.bytes.items);
            try std.testing.expect(try terminal.containsViewportText("beforeafter"));
        }
    }
}

test "status survives alternate screen and soft reset; user acknowledgement and RIS are independent" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b]7501;state=done\x07\x1b[?1049h\x1b[?1049l\x1b[!p");
    try std.testing.expectEqual(.done, terminal.program_status.programStatus().state);
    terminal.program_status.acknowledgeProgramStatus();
    try std.testing.expectEqual(.none, terminal.program_status.programStatus().state);
    try terminal.feedOutput("\x1b]7501;state=blocked:kind=auth\x07");
    terminal.program_status.acknowledgeProgramStatus();
    try std.testing.expectEqual(.blocked, terminal.program_status.programStatus().state);
    try terminal.feedOutput("\x1bc");
    try std.testing.expectEqual(.none, terminal.program_status.programStatus().state);
}

fn checkStatusFeedAllocations(allocator: std.mem.Allocator, api: *const binding.Api) !void {
    var terminal = try Terminal.init(allocator, api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b]7501;state=working:progress=42\x07");
    terminal.feedOutput("\x1b]7501;state=error\x07") catch |err| {
        try std.testing.expectEqual(.working, terminal.program_status.programStatus().state);
        return err;
    };
}
test "status feed allocation and capability sink errors reach the real terminal caller" {
    const api = try binding.Api.load();
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkStatusFeedAllocations, .{&api});
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var replies: TestReply = .{};
    try terminal.attachResponseSink(.{ .context = &replies, .write = TestReply.reject });
    try std.testing.expectError(error.TestPtyWriteFailure, terminal.feedOutput("\x1b]7501;?\x07"));
}

const paths = @import("../shell/directory.zig");
const TestDirectoryOwner = struct {
    directory: paths.PaneDirectory,
    pub fn onDirectoryReport(self: *@This(), report: []const u8) !void {
        try self.directory.applyReport(report, "my-pc");
    }
};

test "WSL OSC 7 directory callbacks decode Linux paths at every real-DLL chunk boundary" {
    const api = try binding.Api.load();
    const distribution = try @import("../shell/wsl_paths.zig").WslDistribution.parse("Ubuntu");
    const output = "\x1b]7;file://localhost/home/Żółć%20O%27Brien\x1b\\\x1b]7;file://remote/home/other\x07";
    for (0..output.len + 1) |boundary| {
        var owner: TestDirectoryOwner = .{ .directory = try paths.PaneDirectory.initForContext(std.testing.allocator, try paths.DirectoryPath.parse("C:\\launch"), .{ .wsl = distribution }) };
        defer owner.directory.deinit();
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        try terminal.attachDirectorySink(&owner);
        try terminal.feedOutput(output[0..boundary]);
        try terminal.feedOutput(output[boundary..]);
        try std.testing.expectEqualStrings("\\\\wsl.localhost\\Ubuntu\\home\\Żółć O'Brien", owner.directory.current().bytes);
    }
}

test "directory callbacks preserve valid reports before invalid/empty reports in the same read" {
    const api = try binding.Api.load();
    var owner: TestDirectoryOwner = .{ .directory = try paths.PaneDirectory.init(std.testing.allocator, try paths.DirectoryPath.parse("C:\\launch")) };
    defer owner.directory.deinit();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.attachDirectorySink(&owner);
    try terminal.feedOutput("\x1b]7;file:///C:/good\x07\x1b]7;file://remote/C:/bad\x07\x1b]7;\x07");
    try std.testing.expectEqualStrings("C:\\good", owner.directory.current().bytes);
}

fn checkDirectoryCallbackAllocations(allocator: std.mem.Allocator, api: *const binding.Api) !void {
    var owner: TestDirectoryOwner = .{ .directory = try paths.PaneDirectory.init(allocator, try paths.DirectoryPath.parse("C:\\launch")) };
    defer owner.directory.deinit();
    var terminal = try Terminal.init(allocator, api);
    defer terminal.deinit();
    try terminal.attachDirectorySink(&owner);
    terminal.feedOutput("\x1b]7;file:///C:/reported\x07") catch |err| {
        try std.testing.expectEqualStrings("C:\\launch", owner.directory.current().bytes);
        return err;
    };
    try std.testing.expectEqualStrings("C:\\reported", owner.directory.current().bytes);
}

test "native directory callback OOM reaches feedOutput and releases both owners" {
    const api = try binding.Api.load();
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkDirectoryCallbackAllocations, .{&api});
}

test "theme changes replace startup OSC overrides and repaint idle text in both directions" {
    const themes = @import("../workspace/terminal_theme.zig");
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b]10;#eeeeee\x07\x1b]11;#111111\x07\x1b]4;1;#222222\x07A\x1b[31mB\x1b[38;2;18;52;86mC");
    _ = try terminal.readFrame();
    for ([_]usize{ themes.default_light_index, themes.default_dark_index, themes.default_light_index }) |index| {
        const theme = themes.themes[index];
        const generation = (try terminal.readFrame()).generation;
        try terminal.applyPalette(theme.foreground, theme.background, theme.cursor, &theme.ansi);
        const frame = try terminal.readFrame();
        try std.testing.expect(frame.generation > generation);
        try std.testing.expectEqual(theme.foreground, frame.cells.items[0].style.foreground);
        try std.testing.expectEqual(theme.background, frame.cells.items[0].style.background);
        try std.testing.expectEqual(theme.ansi[1], frame.cells.items[1].style.foreground);
        try std.testing.expectEqual(@as(u32, 0x123456), frame.cells.items[2].style.foreground);
        try std.testing.expectEqual(theme.background, frame.cells.items[3].style.background);
    }
}

test "OSC palette updates invalidate cached resolved colors" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b[31mX");
    const before = try terminal.readFrame();
    const generation = before.generation;
    try std.testing.expectEqual(@as(u32, 0xff5a5a), before.cells.items[0].style.foreground);
    try terminal.feedOutput("\x1b]4;1;rgb:00/ff/00\x1b\\");
    const after = try terminal.readFrame();
    try std.testing.expectEqual(@as(u32, 0x00ff00), after.cells.items[0].style.foreground);
    try std.testing.expect(after.generation > generation);
}

test "ConPTY-stripped DCS payloads never reach the real DLL grid while intact XTGETTCAP replies and ordinary text survive" {
    const api = try binding.Api.load();
    const stream = "+q4D73\x1b[H+q5463;524742;73657472676266;73657472676262\x1b[H$qm\x1b[K\x1bP+q5463\x1b\\visible xx+qCD12yy cost $q? maybe";
    for (0..stream.len + 1) |split| {
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        var replies: StatusReplyLog = .{};
        defer replies.bytes.deinit(std.testing.allocator);
        try terminal.attachResponseSink(.{ .context = &replies, .write = StatusReplyLog.write });
        try terminal.feedOutput(stream[0..split]);
        try terminal.feedOutput(stream[split..]);
        try std.testing.expect(!try terminal.containsViewportText("+q4D73"));
        try std.testing.expect(!try terminal.containsViewportText("+q5463"));
        try std.testing.expect(!try terminal.containsViewportText("$qm"));
        try std.testing.expect(try terminal.containsViewportText("visible xx+qCD12yy cost $q? maybe"));
        try std.testing.expect(replies.bytes.items.len > 0);
    }
}

test "growing rows on resize does not pull scrollback into the active ConPTY screen" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(5, 3, 8, 16);
    try terminal.feedOutput("1\r\n2\r\n3\r\n4\r\n5");
    try terminal.resize(5, 5, 8, 16);
    const frame = try terminal.readFrame();
    const expected = [_][]const u8{ "3", "4", "5", "", "" };
    for (expected, 0..) |want, row| {
        const first = frame.cellText(frame.cells.items[row * frame.columns]);
        try std.testing.expectEqualStrings(want, first);
    }
}

test "default cursor is bar, DECSCUSR updates and resets shape, and encodeKey stays ConPTY-compatible under Kitty/modifyOtherKeys" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var replies: StatusReplyLog = .{};
    defer replies.bytes.deinit(std.testing.allocator);
    try terminal.attachResponseSink(.{ .context = &replies, .write = StatusReplyLog.write });
    try std.testing.expectEqual(.bar, (try terminal.readFrame()).cursor.shape);
    try terminal.feedOutput("\x1b[2 q");
    try std.testing.expectEqual(.block, (try terminal.readFrame()).cursor.shape);
    try terminal.feedOutput("\x1b[4 q");
    try std.testing.expectEqual(.underline, (try terminal.readFrame()).cursor.shape);
    try terminal.feedOutput("\x1b[0 q");
    try std.testing.expectEqual(.bar, (try terminal.readFrame()).cursor.shape);
    try terminal.feedOutput("\x1b[>1u\x1b[>4;2m\x1b[?u");
    try std.testing.expectEqualStrings("\x1b[?1u", replies.bytes.items);
    var encoded: [64]u8 = undefined;
    try std.testing.expectEqualStrings("\x1b[A", (try terminal.encodeKey(0x26, 0, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[1;2A", (try terminal.encodeKey(0x26, 1, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[27u", (try terminal.encodeKey(0x1b, 0, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[27;3u", (try terminal.encodeKey(0x1b, 4, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[9;2u", (try terminal.encodeKey(0x09, 1, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[13;2u", (try terminal.encodeKey(0x0d, 1, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[13;5u", (try terminal.encodeKey(0x0d, 2, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[32;5u", (try terminal.encodeKey(0x20, 2, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[127;5u", (try terminal.encodeKey(0x08, 2, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[47;5u", (try terminal.encodeKey(0xbf, 2, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[97;3u", (try terminal.encodeKey('A', 4, &encoded)).?);
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKey('A', 0, &encoded));
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKey(0x20, 4, &encoded));
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKeyEvent(0x1b, 0, .release, 0, &encoded));

    // Kitty REPORT_EVENTS and REPORT_ALL modes encode repeat/release and printable base keys.
    try terminal.feedOutput("\x1b[>3u");
    try std.testing.expectEqualStrings("\x1b[27;1:2u", (try terminal.encodeKeyEvent(0x1b, 0, .repeat, 0, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[27;1:3u", (try terminal.encodeKeyEvent(0x1b, 0, .release, 0, &encoded)).?);
    try terminal.feedOutput("\x1b[<u\x1b[>8u");
    try std.testing.expectEqualStrings("\x1b[97u", (try terminal.encodeKeyEvent('A', 0, .press, 'A', &encoded)).?);
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKeyEvent('A', 0, .press, 0x0105, &encoded));

    // Pop back to modifyOtherKeys state 2 with Kitty disabled.
    try terminal.feedOutput("\x1b[<2u");
    try std.testing.expectEqualStrings("\x1b[27;2;9~", (try terminal.encodeKey(0x09, 1, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[27;2;13~", (try terminal.encodeKey(0x0d, 1, &encoded)).?);
}

test "hidden TUI cursor retains its viewport position on both screens" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(80, 24, 8, 16);
    for ([_][]const u8{ "", "\x1b[?1049h" }) |screen| {
        try terminal.feedOutput(screen);
        try terminal.feedOutput("\x1b[8;13H\x1b[?25l");
        const cursor = (try terminal.readFrame()).cursor;
        try std.testing.expect(!cursor.visible);
        try std.testing.expect(cursor.in_viewport);
        try std.testing.expectEqual(@as(u16, 12), cursor.column);
        try std.testing.expectEqual(@as(u16, 7), cursor.row);
        const popup = @import("../workspace/completion_popup.zig");
        const bounds = @import("../workspace/pane_tree.zig").PaneRect{ .x = 0, .y = 0, .width = 800, .height = 596 };
        const grid = @import("../workspace/pane_tree.zig").PaneRect{ .x = 6, .y = 30, .width = 788, .height = 560 };
        const layout = popup.compute(bounds, bounds, grid, 8, 16, if (cursor.in_viewport) .{ .column = cursor.caretColumn(), .row = cursor.row } else null).?;
        try std.testing.expectEqual(@as(f32, 102), layout.bounds.x);
        try std.testing.expectEqual(@as(f32, 162), layout.bounds.y);
        try terminal.feedOutput("\x1b[?25h");
    }
}

test "cursor blink flag follows DECSCUSR, DEC 12 and visibility independently in the real DLL" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try std.testing.expect((try terminal.readFrame()).cursor.blinking);
    const reports = [_][]const u8{ "\x1b[1 q", "\x1b[2 q", "\x1b[3 q", "\x1b[4 q", "\x1b[5 q", "\x1b[6 q", "\x1b[0 q" };
    for (reports, 0..) |report, index| {
        try terminal.feedOutput(report);
        try std.testing.expectEqual(index % 2 == 0, (try terminal.readFrame()).cursor.blinking);
    }
    try terminal.feedOutput("\x1b[?12l");
    try std.testing.expect(!(try terminal.readFrame()).cursor.blinking);
    try terminal.feedOutput("\x1b[?12h\x1b[?25l");
    const hidden = (try terminal.readFrame()).cursor;
    try std.testing.expect(hidden.blinking);
    try std.testing.expect(!hidden.visible);
    try terminal.feedOutput("\x1b[?25h");
    try std.testing.expect((try terminal.readFrame()).cursor.visible);
}

fn checkPasteAllocationFailures(allocator: std.mem.Allocator, api: *const binding.Api) !void {
    var terminal = try Terminal.init(allocator, api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b[?2004h");
    const pasted = try terminal.encodePasteAlloc(allocator, "first\r\nsecond\n\x1b[201~third");
    defer allocator.free(pasted);
    try std.testing.expectEqualStrings("\x1b[200~first\rsecond\rthird\x1b[201~", pasted);
}

test "paste never sends Enter keys without DEC 2004 and preserves bracketed multiline text" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try std.testing.expect(!try terminal.bracketedPaste());
    const plain = try terminal.encodePasteAlloc(std.testing.allocator, "a\r\nb\nc\rd\tę\x03\x04\x7f\r\n");
    defer std.testing.allocator.free(plain);
    try std.testing.expectEqualStrings("a b c d ę ", plain);
    try terminal.feedOutput("\x1b[?2004h");
    try std.testing.expect(try terminal.bracketedPaste());
    const bracketed = try terminal.encodePasteAlloc(std.testing.allocator, "line1\r\n\tline2\n\x1b[201~safe\x1b[200~\n");
    defer std.testing.allocator.free(bracketed);
    try std.testing.expectEqualStrings("\x1b[200~line1\r\tline2\rsafe\r\x1b[201~", bracketed);
    try terminal.feedOutput("\x1b[?2004l");
    try std.testing.expect(!try terminal.bracketedPaste());
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkPasteAllocationFailures, .{&api});
}

test "viewport scroll shortcuts move primary scrollback, yield on alternate screen, and encode Ctrl+Backspace" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(10, 2, 8, 16);
    try terminal.feedOutput("ROW_TOP\r\nROW_MID1\r\nROW_MID2\r\nROW_BOT1\r\nROW_BOT2");
    try std.testing.expect(try terminal.containsViewportText("ROW_BOT2"));
    try std.testing.expect(try terminal.scrollViewportShortcut(0x21, 1));
    try std.testing.expect(try terminal.containsViewportText("ROW_MID1"));
    try std.testing.expect(try terminal.scrollViewportShortcut(0x24, 2));
    try std.testing.expect(try terminal.containsViewportText("ROW_TOP"));
    try std.testing.expect(try terminal.scrollViewportShortcut(0x22, 1));
    try std.testing.expect(try terminal.containsViewportText("ROW_MID2"));
    try std.testing.expect(try terminal.scrollViewportShortcut(0x23, 2));
    try std.testing.expect(try terminal.containsViewportText("ROW_BOT2"));
    try terminal.feedOutput("\x1b[?1049h");
    try std.testing.expect(try terminal.isAlternateScreen());
    try std.testing.expect(!try terminal.scrollViewportShortcut(0x24, 2));
    try std.testing.expect(!try terminal.scrollViewportShortcut(0x21, 1));
    var encoded: [64]u8 = undefined;
    try std.testing.expectEqualStrings("\x17", (try terminal.encodeKey(0x08, 2, &encoded)).?);
    try std.testing.expectEqualStrings("\x7f", (try terminal.encodeKey(0x08, 0, &encoded)).?);
    try std.testing.expectEqualStrings("\x7f", (try terminal.encodeKey(0x08, 1, &encoded)).?);
    try std.testing.expectError(error.InvalidTerminalBufferLength, terminal.encodeKey(0x08, 0, encoded[0..0]));
    for ([_]u32{ 0, 1, 2, 3 }) |mods| {
        try std.testing.expectEqualStrings("\x1b", (try terminal.encodeKey(0x1b, mods, &encoded)).?);
    }
    for ([_]u32{ 4, 5, 6, 7 }) |mods| {
        try std.testing.expectEqualStrings("\x1b\x1b", (try terminal.encodeKey(0x1b, mods, &encoded)).?);
    }
    try std.testing.expectError(error.InvalidTerminalBufferLength, terminal.encodeKey(0x1b, 0, encoded[0..0]));
    try std.testing.expectError(error.InvalidTerminalBufferLength, terminal.encodeKey(0x1b, 4, encoded[0..1]));
    try std.testing.expectEqualStrings("\t", (try terminal.encodeKey(0x09, 0, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[Z", (try terminal.encodeKey(0x09, 1, &encoded)).?);
    try std.testing.expectEqualStrings("\r", (try terminal.encodeKey(0x0d, 0, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[27;2;13~", (try terminal.encodeKey(0x0d, 1, &encoded)).?);
    try std.testing.expectEqualStrings("\x00", (try terminal.encodeKey(0x20, 2, &encoded)).?);
    try std.testing.expectEqualStrings("\x1f", (try terminal.encodeKey(0xbf, 2, &encoded)).?);
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKey('A', 4, &encoded));
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeKey(0x20, 4, &encoded));

    // DEC 1004 focus reporting encodes CSI I / CSI O only while enabled.
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeFocusEvent(true, &encoded));
    try terminal.feedOutput("\x1b[?1004h");
    try std.testing.expectEqualStrings("\x1b[I", (try terminal.encodeFocusEvent(true, &encoded)).?);
    try std.testing.expectEqualStrings("\x1b[O", (try terminal.encodeFocusEvent(false, &encoded)).?);
    try terminal.feedOutput("\x1b[?1004l");
    try std.testing.expectEqual(@as(?[]const u8, null), try terminal.encodeFocusEvent(true, &encoded));
}

test "input reveal returns primary history to the cursor, is idle at bottom and leaves alternate screen alone" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(16, 2, 8, 16);
    try terminal.feedOutput("old\r\nolder\r\nrecent\r\nlive");
    terminal.scrollToTop();
    try std.testing.expect(try terminal.containsViewportText("old"));
    try std.testing.expect(try terminal.revealInput());
    try std.testing.expect(try terminal.containsViewportText("live"));
    try std.testing.expect(!try terminal.revealInput());
    try terminal.feedOutput("\x1b[?1049hTUI");
    try std.testing.expect(!try terminal.revealInput());
    try std.testing.expect(try terminal.containsViewportText("TUI"));
    try terminal.feedOutput("\x1b[?1049l");
    try std.testing.expect(!try terminal.revealInput());
}

const ClipboardLog = struct {
    allocator: std.mem.Allocator,
    writes: std.ArrayList([]u8) = .empty,
    pub fn deinit(self: *ClipboardLog) void {
        for (self.writes.items) |entry| self.allocator.free(entry);
        self.writes.deinit(self.allocator);
    }
    pub fn onClipboardWrite(self: *ClipboardLog, bytes: []const u8) !void {
        const copy = try self.allocator.dupe(u8, bytes);
        errdefer self.allocator.free(copy);
        try self.writes.append(self.allocator, copy);
    }
};

test "real terminal selections across blank lines produce text-only copy feedback spans" {
    const feedback = @import("../app/copy_feedback.zig");
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(12, 5, 8, 16);
    try terminal.feedOutput("alpha\r\n\r\n beta");
    try terminal.setKeyboardSelection(0, 0, 12, 4);
    const Span = struct { row: u16, start_col: u16, end_col: u16 };
    var spans: std.ArrayList(Span) = .empty;
    defer spans.deinit(std.testing.allocator);
    try feedback.collectContentSpans(std.testing.allocator, &spans, try terminal.readFrame(), null);
    try std.testing.expectEqualSlices(Span, &.{
        .{ .row = 0, .start_col = 0, .end_col = 5 },
        .{ .row = 2, .start_col = 1, .end_col = 5 },
    }, spans.items);
}

test "busy clipboard does not poison the parser and subsequent OSC copies can succeed" {
    const Provider = struct {
        busy: bool = true,
        writes: usize = 0,
        pub fn onClipboardWrite(self: *@This(), _: []const u8) !void {
            self.writes += 1;
            if (self.busy) return error.ClipboardWriteFailed;
        }
    };
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var provider: Provider = .{};
    try terminal.attachClipboardSink(&provider);
    try terminal.feedOutput("before\x1b]52;c;b2s=\x07after");
    try std.testing.expectEqual(@as(usize, 1), provider.writes);
    try std.testing.expect(terminal.callback_error == null);
    try std.testing.expect(try terminal.containsViewportText("beforeafter"));
    provider.busy = false;
    try terminal.feedOutput("\x1b]52;c;b2s=\x07 recovered");
    try std.testing.expectEqual(@as(usize, 2), provider.writes);
    try std.testing.expect(try terminal.containsViewportText("recovered"));
    // Empty clipboard writes exercise a separate callback branch.
    provider.busy = true;
    try terminal.feedOutput("\x1b]52;c;\x07 still alive");
    try std.testing.expect(terminal.callback_error == null);
    try std.testing.expect(try terminal.containsViewportText("still alive"));
}

test "copy feedback validates parsed source after split OSC and TUI redraws, not inside the clipboard callback" {
    const feedback = @import("../app/copy_feedback.zig");
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var log: ClipboardLog = .{ .allocator = std.testing.allocator };
    defer log.deinit();
    try terminal.attachClipboardSink(&log);
    try terminal.resize(24, 6, 8, 16);
    try terminal.feedOutput("\x1b[?1049h\x1b[1;1H 1  \x1b[7malpha\x1b[0m\r\n 2    \x1b[7mbeta\x1b[0m");
    var before: feedback.Snapshot = .{};
    defer before.deinit(std.testing.allocator);
    try before.capture(std.testing.allocator, try terminal.readFrame(), 1000);
    // The provider writes the clipboard before repainting its own selection.
    try terminal.feedOutput("\x1b]52;c;YWxwaGEK");
    try terminal.feedOutput("YmV0YQ==\x07\x1b[1;5Halpha\x1b[2;7Hbeta");
    try std.testing.expectEqual(@as(usize, 1), log.writes.items.len);
    const copied = log.writes.items[0];
    const box = feedback.unchanged(std.testing.allocator, &before, try terminal.readFrame(), copied).?;
    try std.testing.expectEqual(@as(u16, 0), box.first_row);
    try std.testing.expectEqual(@as(u16, 1), box.last_row);
    // A later output block completing a delete must revoke the same candidate.
    try terminal.feedOutput("\x1b[1;1H\x1b[2K");
    try std.testing.expect(feedback.unchanged(std.testing.allocator, &before, try terminal.readFrame(), copied) == null);
}

fn checkClipboardAllocationFailures(allocator: std.mem.Allocator, api: *const binding.Api) !void {
    var terminal = try Terminal.init(allocator, api);
    defer terminal.deinit();
    var log: ClipboardLog = .{ .allocator = allocator };
    defer log.deinit();
    try terminal.attachClipboardSink(&log);
    try terminal.feedOutput("\x1b]52;c;b2s=\x07");
    try std.testing.expectEqual(@as(usize, 1), log.writes.items.len);
    try std.testing.expectEqualStrings("ok", log.writes.items[0]);
}

test "write-only OSC 52 and OSC 1337 Copy sequences decode Unicode across splits while ignoring reads, primary selection, invalid UTF-8 and oversized writes" {
    const api = try binding.Api.load();
    const copied = "Zażółć 漢 🦀 e\u{0301}\nsecond line";
    var encoded_buf: [128]u8 = undefined;
    const encoded = std.base64.standard.Encoder.encode(&encoded_buf, copied);
    for ([_][]const u8{ "\x07", "\x1b\\" }) |terminator| {
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        var log: ClipboardLog = .{ .allocator = std.testing.allocator };
        defer log.deinit();
        try terminal.attachClipboardSink(&log);
        var stream: [256]u8 = undefined;
        const payload = try std.fmt.bufPrint(&stream, "before\x1b]52;c;{s}{s}after", .{ encoded, terminator });
        for (payload) |byte| try terminal.feedOutput(&.{byte});
        try std.testing.expectEqual(@as(usize, 1), log.writes.items.len);
        try std.testing.expectEqualStrings(copied, log.writes.items[0]);
        try std.testing.expect(try terminal.containsViewportText("beforeafter"));
    }
    {
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        var log: ClipboardLog = .{ .allocator = std.testing.allocator };
        defer log.deinit();
        try terminal.attachClipboardSink(&log);
        try terminal.feedOutput("\x1b]52;c;?\x07\x1b]52;c;invalid!\x07\x1b]52;p;aGVsbG8=\x07\x1b]52;c;/w==\x07after");
        try std.testing.expectEqual(@as(usize, 0), log.writes.items.len);
        try std.testing.expect(try terminal.containsViewportText("after"));
        try terminal.feedOutput("\x1b]1337;Copy=:b2s=\x07");
        try std.testing.expectEqual(@as(usize, 1), log.writes.items.len);
        try std.testing.expectEqualStrings("ok", log.writes.items[0]);
    }
    {
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        var log: ClipboardLog = .{ .allocator = std.testing.allocator };
        defer log.deinit();
        try terminal.attachClipboardSink(&log);
        const text = try std.testing.allocator.alloc(u8, 20_000);
        defer std.testing.allocator.free(text);
        @memset(text, 'x');
        const b64_len = std.base64.standard.Encoder.calcSize(text.len);
        const packet = try std.testing.allocator.alloc(u8, 7 + b64_len + 2);
        defer std.testing.allocator.free(packet);
        @memcpy(packet[0..7], "\x1b]52;c;");
        _ = std.base64.standard.Encoder.encode(packet[7 .. 7 + b64_len], text);
        @memcpy(packet[7 + b64_len ..], "\x1b\\");
        var offset: usize = 0;
        while (offset < packet.len) : (offset += 37) {
            try terminal.feedOutput(packet[offset..@min(offset + 37, packet.len)]);
        }
        try std.testing.expectEqual(@as(usize, 1), log.writes.items.len);
        try std.testing.expectEqualStrings(text, log.writes.items[0]);
    }
    {
        var terminal = try Terminal.init(std.testing.allocator, &api);
        defer terminal.deinit();
        var log: ClipboardLog = .{ .allocator = std.testing.allocator };
        defer log.deinit();
        try terminal.attachClipboardSink(&log);
        const huge = try std.testing.allocator.alloc(u8, 7 + 1024 * 1024 + 13);
        defer std.testing.allocator.free(huge);
        @memcpy(huge[0..7], "\x1b]52;c;");
        @memset(huge[7 .. 7 + 1024 * 1024], 'A');
        @memcpy(huge[7 + 1024 * 1024 ..], "\x07\x1b]52;c;b2s=\x07");
        try terminal.feedOutput(huge);
        try std.testing.expectEqual(@as(usize, 1), log.writes.items.len);
        try std.testing.expectEqualStrings("ok", log.writes.items[0]);
    }
    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkClipboardAllocationFailures, .{&api});
}

test "BEL control latches background attention without firing on OSC BEL terminators or changing program status" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.feedOutput("\x1b]7;file:///C:/project\x07\x1b]7501;state=working\x07\x1b]133;A\x07\x1b]0;Window Title\x07");
    try std.testing.expect(!terminal.program_status.takeAttention());
    try terminal.feedOutput("before\x07after");
    try std.testing.expect(terminal.program_status.takeAttention());
    try std.testing.expect(!terminal.program_status.takeAttention());
    try std.testing.expectEqual(.none, terminal.program_status.programStatus().state);
    try std.testing.expect(try terminal.containsViewportText("beforeafter"));
    try terminal.feedOutput("\x07\x1bc");
    try std.testing.expect(!terminal.program_status.takeAttention());
}

test "OSC 0 and OSC 2 update sanitized terminal title and reset on shell prefix or RIS" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try std.testing.expectEqualStrings("", terminal.title.slice());
    try terminal.feedOutput("\x1b]0;App.xaml.cs [+] - nvim\x07");
    try std.testing.expectEqualStrings("App.xaml.cs*", terminal.title.slice());
    try terminal.feedOutput("\x1b]2;Administrator: Windows PowerShell\x1b\\");
    try std.testing.expectEqualStrings("", terminal.title.slice());
    try terminal.feedOutput("\x1b]2;claude - Fix rendering pipeline\x07");
    try std.testing.expectEqualStrings("Fix rendering pipeline", terminal.title.slice());
    try terminal.feedOutput("\x1bc");
    try std.testing.expectEqualStrings("", terminal.title.slice());
}

fn checkSelectionAllocationFailures(allocator: std.mem.Allocator, api: *const binding.Api) !void {
    var terminal = try Terminal.init(allocator, api);
    defer terminal.deinit();
    try terminal.resize(10, 4, 8, 16);
    try terminal.feedOutput("hello_world\r\nsecond");
    try terminal.setKeyboardSelection(0, 0, 5, 0);
    const selected = (try terminal.selectedTextAlloc(allocator, true)) orelse return error.MissingSelectedText;
    defer allocator.free(selected);
    try std.testing.expectEqualStrings("hello", selected);
}

test "selection gestures, keyboard selection, cell highlight flags and soft-wrap unwrapping match Ghostty" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(8, 4, 8, 16);
    try terminal.feedOutput("abcdefghij\r\nword_two rest");
    try std.testing.expect(!try terminal.hasSelection());
    try std.testing.expectEqual(@as(?[]u8, null), try terminal.selectedTextAlloc(std.testing.allocator, true));

    // Soft-wrapped line selection (row 0..1) unwraps without inserting an artificial newline.
    try terminal.setKeyboardSelection(0, 0, 2, 1);
    try std.testing.expect(try terminal.hasSelection());
    const unwrapped = (try terminal.selectedTextAlloc(std.testing.allocator, true)).?;
    defer std.testing.allocator.free(unwrapped);
    try std.testing.expectEqualStrings("abcdefghij", unwrapped);
    const frame = try terminal.readFrame();
    try std.testing.expect(frame.cells.items[0].selected);
    try std.testing.expect(frame.cells.items[7].selected);
    try std.testing.expect(frame.cells.items[8].selected);
    try std.testing.expect(frame.cells.items[9].selected);
    try std.testing.expect(!frame.cells.items[10].selected);

    // Double-click on "word_two" on row 2 selects the whole word.
    try terminal.clearSelection(true);
    try std.testing.expect(!try terminal.hasSelection());
    try std.testing.expectEqual(@as(u8, 1), try terminal.selectionPress(1, 2, 12.0, 40.0));
    try terminal.selectionRelease(1, 2);
    try std.testing.expectEqual(@as(u8, 2), try terminal.selectionPress(1, 2, 12.0, 40.0));
    try terminal.selectionRelease(1, 2);
    const word = (try terminal.selectedTextAlloc(std.testing.allocator, true)).?;
    defer std.testing.allocator.free(word);
    try std.testing.expectEqualStrings("word_two", word);

    // Triple-click on row 2 selects the entire logical line (including soft-wrapped continuation on row 3).
    try std.testing.expectEqual(@as(u8, 3), try terminal.selectionPress(1, 2, 12.0, 40.0));
    try terminal.selectionRelease(1, 2);
    const line = (try terminal.selectedTextAlloc(std.testing.allocator, true)).?;
    defer std.testing.allocator.free(line);
    try std.testing.expectEqualStrings("word_two rest", line);

    try std.testing.checkAllAllocationFailures(std.testing.allocator, checkSelectionAllocationFailures, .{&api});
}

test "extendKeyboardSelection and consumeKeyboardSelectionBackspaces handle word navigation, wide glyphs, and cursor-end deletion" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 4, 8, 16);
    try terminal.feedOutput("first\r\ncmd arg1 界x");

    // Ctrl+Shift+Left from cursor at end of "cmd arg1 界x" (col 12, row 1) selects "界x" (3 cells, 2 codepoints).
    try std.testing.expect(try terminal.extendKeyboardSelection(0x25, 3));
    {
        const text = (try terminal.selectedTextAlloc(std.testing.allocator, true)).?;
        defer std.testing.allocator.free(text);
        try std.testing.expectEqualStrings("界x", text);
    }
    try std.testing.expectEqual(@as(usize, 2), try terminal.consumeKeyboardSelectionBackspaces());
    try std.testing.expect(!try terminal.hasSelection());

    // Shift+Home selects the entire current line up to the cursor ("cmd arg1 界x" = 11 codepoints).
    try std.testing.expect(try terminal.extendKeyboardSelection(0x24, 1));
    try std.testing.expectEqual(@as(usize, 11), try terminal.consumeKeyboardSelectionBackspaces());

    // Selections crossing a hard newline cannot be deleted via backspaces.
    try terminal.setKeyboardSelection(0, 0, 12, 1);
    try std.testing.expectEqual(@as(usize, 0), try terminal.consumeKeyboardSelectionBackspaces());

    // Alternate screen yields keyboard selection chords back to the terminal application.
    try terminal.feedOutput("\x1b[?1049h");
    try std.testing.expect(!try terminal.extendKeyboardSelection(0x25, 1));
}

test "optimistic selection replacement updates frame immediately, absorbs intermediate shell echoes, and converges on final output" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(24, 4, 8, 16);
    try terminal.feedOutput("echo hello world");

    // Select "hello" (cols 5..10) while cursor is at end of line (col 16) and replace with "X".
    try terminal.setKeyboardSelection(5, 0, 10, 0);
    const edit = (try terminal.consumeSelectionEditWithPreview("X")).?;
    try std.testing.expectEqual(@as(usize, 6), edit.left);
    try std.testing.expectEqual(@as(usize, 5), edit.backward);
    try std.testing.expect(!try terminal.hasSelection());

    // Frame immediately reflects "echo X world" with cursor at col 6 before any PTY output arrives.
    var frame = try terminal.readFrame();
    try std.testing.expect(try terminal.containsViewportText("echo X world"));
    try std.testing.expect(!try terminal.containsViewportText("hello"));
    try std.testing.expectEqual(@as(u16, 6), frame.cursor.caretColumn());
    for (frame.cells.items) |cell| try std.testing.expect(!cell.selected);

    // Follow-up typing and backspace while waiting for the shell also update the optimistic frame immediately.
    try std.testing.expect(terminal.advanceOptimisticEdit("Y"));
    try std.testing.expect(try terminal.containsViewportText("echo XY world"));
    try std.testing.expectEqual(@as(u16, 7), (try terminal.readFrame()).cursor.caretColumn());
    try std.testing.expect(terminal.backspaceOptimisticEdit());
    try std.testing.expect(try terminal.containsViewportText("echo X world"));
    try std.testing.expectEqual(@as(u16, 6), (try terminal.readFrame()).cursor.caretColumn());

    // Intermediate shell output (cursor moving left, partial deletion) must not flash "hello" back onto the screen.
    try terminal.feedOutput("\x1b[6D");
    try std.testing.expect(try terminal.containsViewportText("echo X world"));
    try std.testing.expect(!try terminal.containsViewportText("hello"));
    try terminal.feedOutput("\x1b[3Dhe world   \x1b[8G");
    try std.testing.expect(try terminal.containsViewportText("echo X world"));

    // Final shell redraw with syntax highlighting converges and releases the optimistic hold.
    try terminal.feedOutput("\r\x1b[2Kecho \x1b[32mX\x1b[0m world\x1b[7G");
    frame = try terminal.readFrame();
    try std.testing.expect(!terminal.optimistic_edit.active);
    try std.testing.expect(try terminal.containsViewportText("echo X world"));
    try std.testing.expectEqual(@as(u16, 6), frame.cursor.caretColumn());
    try std.testing.expectEqual(@as(u32, 0x5af05a), frame.cells.items[5].style.foreground);
}

test "mouse tracking priority, partial mode reset resilience, SGR/pixel formats, wheel, motion deduplication, and DEC 2026/2048" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 10, 10, 20);
    var out: [64]u8 = undefined;

    try std.testing.expect(!try terminal.isMouseTracking());
    try std.testing.expectEqual(MouseTrackingMode.none, try terminal.mouseTrackingMode());
    try std.testing.expectEqual(MouseFormat.x10, try terminal.mouseFormat());
    try std.testing.expectEqualStrings("", try terminal.encodeMouse(.press, .left, 0, 15.0, 25.0, true, &out));

    // Enabling 1000 and 1002, then resetting 1000 must keep 1002 active rather than collapsing to none.
    try terminal.feedOutput("\x1b[?1000h\x1b[?1002h\x1b[?1006h\x1b[?1000l");
    try std.testing.expect(try terminal.isMouseTracking());
    try std.testing.expectEqual(MouseTrackingMode.button, try terminal.mouseTrackingMode());
    try std.testing.expectEqual(MouseFormat.sgr, try terminal.mouseFormat());

    // Cell (1, 1) in 0-based (x=15..19, y=25..39 with 10x20 cells) is (2, 2) in 1-based SGR coordinates.
    try std.testing.expectEqualStrings("\x1b[<0;2;2M", try terminal.encodeMouse(.press, .left, 0, 15.0, 25.0, true, &out));
    // Motion within the same cell is deduplicated; moving to cell (3, 2) -> 1-based (4, 3) emits button-motion 32.
    try std.testing.expectEqualStrings("", try terminal.encodeMouse(.motion, .left, 0, 18.0, 29.0, true, &out));
    try std.testing.expectEqualStrings("\x1b[<32;4;3M", try terminal.encodeMouse(.motion, .left, 0, 35.0, 45.0, true, &out));
    // Unpressed motion is filtered in button-event mode (1002) but emitted in any-event mode (1003).
    try std.testing.expectEqualStrings("", try terminal.encodeMouse(.motion, .none, 0, 55.0, 45.0, false, &out));
    try terminal.feedOutput("\x1b[?1003h");
    try std.testing.expectEqual(MouseTrackingMode.any, try terminal.mouseTrackingMode());
    try std.testing.expectEqualStrings("\x1b[<35;6;3M", try terminal.encodeMouse(.motion, .none, 0, 55.0, 45.0, false, &out));
    try std.testing.expectEqualStrings("\x1b[<0;6;3m", try terminal.encodeMouse(.release, .left, 0, 55.0, 45.0, false, &out));

    // Wheel up/down in SGR format (buttons 64 and 65).
    try std.testing.expectEqualStrings("\x1b[<64;2;2M", try terminal.encodeMouse(.press, .wheel_up, 0, 15.0, 25.0, false, &out));
    try std.testing.expectEqualStrings("\x1b[<65;2;2M", try terminal.encodeMouse(.press, .wheel_down, 0, 15.0, 25.0, false, &out));

    // SGR-Pixels format (1016) encodes pixel coordinates directly.
    try terminal.feedOutput("\x1b[?1016h");
    try std.testing.expectEqual(MouseFormat.sgr_pixels, try terminal.mouseFormat());
    try std.testing.expectEqualStrings("\x1b[<0;15;25M", try terminal.encodeMouse(.press, .left, 0, 15.0, 25.0, true, &out));

    // Synchronized output (DEC 2026) and in-band resize (DEC 2048) live mode bits.
    try std.testing.expect(!try terminal.synchronizedOutput());
    try std.testing.expect(!try terminal.inBandResize());
    try terminal.feedOutput("\x1b[?2026h\x1b[?2048h");
    try std.testing.expect(try terminal.synchronizedOutput());
    try std.testing.expect(try terminal.inBandResize());
    try terminal.feedOutput("\x1b[?2026l\x1b[?2048l");
    try std.testing.expect(!try terminal.synchronizedOutput());
    try std.testing.expect(!try terminal.inBandResize());
}

test "RIS clears mouse motion deduplication before a new application tracks the same cell" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 10, 10, 20);
    var out: [64]u8 = undefined;
    const enable = "\x1b[?1003h\x1b[?1006h";
    try terminal.feedOutput(enable);
    try std.testing.expectEqualStrings("\x1b[<35;2;2M", try terminal.encodeMouse(.motion, .none, 0, 15, 25, false, &out));
    try std.testing.expectEqualStrings("", try terminal.encodeMouse(.motion, .none, 0, 15, 25, false, &out));
    try terminal.feedOutput("\x1bc" ++ enable);
    try std.testing.expectEqualStrings("\x1b[<35;2;2M", try terminal.encodeMouse(.motion, .none, 0, 15, 25, false, &out));
    try std.testing.expectEqualStrings("", try terminal.encodeMouse(.motion, .none, 0, 15, 25, false, &out));
}

test "renderer device warmup joins on abort, preserves WARP pixels and supports synchronous recovery" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, "renderer-startup" }, .max_output_bytes = 64 * 1024 });
    defer allocator.free(output.stdout);
    defer allocator.free(output.stderr);
    if (!std.meta.eql(std.process.Child.Term{ .Exited = 0 }, output.term)) std.debug.print("{s}", .{output.stderr});
    try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
}

test "terminal font ink bounds cover italics, combining marks and fitted icons at mixed DPI" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, "terminal-font" }, .max_output_bytes = 64 * 1024 });
    defer allocator.free(output.stdout);
    defer allocator.free(output.stderr);
    if (!std.meta.eql(std.process.Child.Term{ .Exited = 0 }, output.term)) std.debug.print("{s}", .{output.stderr});
    try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
}

test "Kitty D3D12 WARP renders alpha and reuses textures until their generation changes" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, "kitty-renderer" }, .max_output_bytes = 64 * 1024 });
    defer allocator.free(output.stdout);
    defer allocator.free(output.stderr);
    try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
}

test "bundled ConPTY forwards TUI protocol replies including DCS, OSC, DECRPM, XTWINOPS and Kitty" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, "tui-replies" }, .max_output_bytes = 64 * 1024 });
    defer allocator.free(output.stdout);
    defer allocator.free(output.stderr);
    try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
    try std.testing.expect(std.mem.indexOf(u8, output.stdout, "TUI_REPLIES_OK") != null);

    const api = try binding.Api.load();
    var terminal = try Terminal.init(allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 5, 8, 16);
    var reply: StatusReplyLog = .{};
    defer reply.bytes.deinit(allocator);
    try terminal.attachResponseSink(.{ .context = &reply, .write = StatusReplyLog.write });
    try terminal.feedOutput("\x1b[>q\x1b]11;?\x1b\\\x1b[?2026$p\x1b[18t\x1b[?u");
    try std.testing.expectEqualStrings("\x1bP>|Vex\x1b\\\x1b]11;rgb:2828/2c2c/3434\x1b\\\x1b[?2026;2$y\x1b[8;5;40t\x1b[?0u", reply.bytes.items);
}

test "bundled ConPTY forwards Kitty graphics to the image snapshot" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, "kitty-graphics" }, .max_output_bytes = 64 * 1024 });
    defer allocator.free(output.stdout);
    defer allocator.free(output.stderr);
    try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
    const api = try binding.Api.load();
    var terminal = try Terminal.init(allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 5, 9, 17);
    var reply: TestReply = .{};
    try terminal.attachResponseSink(.{ .context = &reply, .write = TestReply.write });
    try terminal.feedOutput(output.stdout);
    try std.testing.expectEqualStrings("\x1b_Gi=43;OK\x1b\\", reply.bytes[0..reply.length]);
    const frame = try terminal.readFrame();
    try std.testing.expectEqual(@as(usize, 1), frame.graphics.placements.items.len);
    try std.testing.expectEqualSlices(u8, &.{ 255, 0, 0, 255, 0, 255, 0, 255 }, frame.graphics.images.items[0].rgba);
    try std.testing.expect(try terminal.containsViewportText("KITTY_TRANSPORT_END"));
    try std.testing.expect(std.mem.indexOf(u8, output.stdout, "KITTY_REPLY_OK") != null);
}

test "bundled ConPTY forwards color scheme negotiation to the host terminal" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, "color-scheme" }, .max_output_bytes = 64 * 1024 });
    defer allocator.free(output.stdout);
    defer allocator.free(output.stderr);
    try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
    try std.testing.expect(std.mem.indexOf(u8, output.stdout, "\x1b[?2031$p") != null);
    try std.testing.expect(std.mem.indexOf(u8, output.stdout, "\x1b[?2031h") != null);
    try std.testing.expect(std.mem.indexOf(u8, output.stdout, "\x1b[?996n") != null);
    try std.testing.expect(std.mem.indexOf(u8, output.stdout, "COLOR_SCHEME_REPLY_OK") != null);
}

test "bundled ConPTY preserves erase semantics from child output through the terminal" {
    const allocator = std.testing.allocator;
    const directory = try std.fs.selfExeDirPathAlloc(allocator);
    defer allocator.free(directory);
    const fixture = try std.fs.path.join(allocator, &.{ directory, "vex-conpty-fixture.exe" });
    defer allocator.free(fixture);
    const api = try binding.Api.load();
    for ([_][]const u8{ "all", "screen", "history", "alternate" }) |scenario| {
        const output = try std.process.Child.run(.{ .allocator = allocator, .argv = &.{ fixture, scenario }, .max_output_bytes = 64 * 1024 });
        defer allocator.free(output.stdout);
        defer allocator.free(output.stderr);
        try std.testing.expectEqual(std.process.Child.Term{ .Exited = 0 }, output.term);
        try std.testing.expect(std.mem.indexOf(u8, output.stdout, "OLD_PROMPT") != null);
        if (!std.mem.eql(u8, scenario, "screen")) try std.testing.expect(std.mem.indexOf(u8, output.stdout, "\x1b[3J") != null);
        var terminal = try Terminal.init(allocator, &api);
        defer terminal.deinit();
        try terminal.resize(40, 5, 8, 16);
        var reply: TestReply = .{};
        try terminal.attachResponseSink(.{ .context = &reply, .write = TestReply.write });
        for (output.stdout) |byte| try terminal.feedOutput(&.{byte});
        try std.testing.expect(try terminal.containsViewportText("NEW_PROMPT"));
        const keep_screen = std.mem.eql(u8, scenario, "history") or std.mem.eql(u8, scenario, "alternate");
        try std.testing.expectEqual(keep_screen, try terminal.containsViewportText("ROW_4"));
        const keep_history = std.mem.eql(u8, scenario, "screen") or std.mem.eql(u8, scenario, "alternate");
        try std.testing.expectEqual(keep_history, (try terminal.scrollbar()).isVisible());
        try terminal.scrollToRow(0);
        try std.testing.expectEqual(keep_history, try terminal.containsViewportText("OLD_PROMPT"));
    }
}

test "erase saved lines removes scrollback even when viewing older output" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 4, 8, 16);
    try terminal.feedOutput("OLD_PROMPT\r\n1\r\n2\r\n3\r\n4\r\n5");
    try std.testing.expect((try terminal.scrollbar()).isVisible());
    try terminal.scrollToRow(0);
    for ("\x1b[H\x1b[2J\x1b[3J") |byte| try terminal.feedOutput(&.{byte});
    try terminal.scrollToRow(0);
    try std.testing.expect(!try terminal.containsViewportText("OLD_PROMPT"));
    try std.testing.expect(!(try terminal.scrollbar()).isVisible());
}

test "scrollbar state and scrollToRow seek exact scrollback offsets" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 4, 8, 16);

    try std.testing.expect(!(try terminal.scrollbar()).isVisible());
    try terminal.feedOutput("ROW_0\r\nROW_1\r\nROW_2\r\nROW_3\r\nROW_4\r\nROW_5\r\nROW_6\r\nROW_7");
    const bottom = try terminal.scrollbar();
    try std.testing.expect(bottom.isVisible());
    try std.testing.expectEqual(@as(u64, 8), bottom.total);
    try std.testing.expectEqual(@as(u64, 4), bottom.len);
    try std.testing.expectEqual(@as(u64, 4), bottom.offset);

    try terminal.scrollToRow(0);
    try std.testing.expectEqual(@as(u64, 0), (try terminal.scrollbar()).offset);
    try std.testing.expect(try terminal.containsViewportText("ROW_0"));
    try std.testing.expect(!try terminal.containsViewportText("ROW_7"));

    try terminal.scrollToRow(2);
    try std.testing.expectEqual(@as(u64, 2), (try terminal.scrollbar()).offset);
    try std.testing.expect(try terminal.containsViewportText("ROW_2"));

    try terminal.scrollToRow(99);
    try std.testing.expectEqual(@as(u64, 4), (try terminal.scrollbar()).offset);
    try std.testing.expect(try terminal.containsViewportText("ROW_7"));
}

test "fractional scrolling guard preserves styles and Unicode without moving the viewport or selection state" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 4, 8, 16);
    for (0..12) |row| {
        var buffer: [128]u8 = undefined;
        try terminal.feedOutput(try std.fmt.bufPrint(&buffer, "\x1b[38;2;{d};40;80mR{d} é 界\x1b[0m\r\n", .{ row * 10, row }));
    }
    try terminal.scrollToRow(0);
    terminal.kb_selection_active = true;
    const before = try terminal.scrollbar();
    const guard = (try terminal.readScrollGuard()).?;
    try std.testing.expectEqualDeep(before, try terminal.scrollbar());
    try std.testing.expect(terminal.kb_selection_active);
    const generation = (try terminal.readFrame()).generation;
    try std.testing.expect((try terminal.readScrollGuard()).? == guard);
    try std.testing.expectEqual(generation, (try terminal.readFrame()).generation);
    try terminal.scrollToRow(1);
    const reference = try terminal.readFrame();
    for (guard.cells.items, reference.cells.items[3 * 20 ..][0..20]) |actual, expected| {
        try std.testing.expectEqualDeep(expected.style, actual.style);
        try std.testing.expectEqual(expected.width, actual.width);
        try std.testing.expectEqualStrings(reference.cellText(expected), guard.cellText(actual));
    }
    terminal.scrollToBottom();
    try std.testing.expect(try terminal.readScrollGuard() == null);
}

test "fractional scroll guard retains an image just below the viewport and releases deleted pixels" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(20, 4, 8, 16);
    try terminal.feedOutput("0\r\n1\r\n2\r\n3\r\n\x1b_Ga=T,f=24,s=2,v=1,i=42,c=2,r=1,C=1,z=-1;/wAAAP8A\x1b\\\r\n5\r\n6\r\n7");
    terminal.scrollToTop();
    var stage: []const u8 = "base viewport";
    errdefer std.debug.print("image scroll guard failure at {s}\n", .{stage});
    try std.testing.expectEqual(@as(usize, 0), (try terminal.readFrame()).graphics.placements.items.len);
    stage = "guard row";
    const guard = (try terminal.readScrollGuard()).?;
    try std.testing.expectEqual(@as(usize, 1), guard.graphics.placements.items.len);
    try std.testing.expectEqual(@as(i32, 0), guard.graphics.placements.items[0].row);
    try std.testing.expectEqual(@as(i32, -1), guard.graphics.placements.items[0].z);
    try std.testing.expectEqual(@as(usize, 1), guard.graphics.images.items.len);
    try std.testing.expectEqual(@as(usize, 0), (try terminal.readFrame()).graphics.placements.items.len);
    stage = "image deletion";
    try terminal.feedOutput("\x1b_Ga=d,d=I,i=42\x1b\\");
    const cleared = (try terminal.readScrollGuard()).?;
    try std.testing.expectEqual(@as(usize, 0), cleared.graphics.images.items.len);
}

test "OSC 8 hyperlinks resolve span, URL, wide characters, and reject unsafe schemes" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 4, 8, 16);
    try terminal.feedOutput(
        "\x1b]8;;https://ziglang.org/docs\x07Docs\x1b]8;;\x07 " ++
            "\x1b]8;;javascript:alert(1)\x07Bad\x1b]8;;\x07 " ++
            "\x1b]8;;file:///C:/repo/a.txt\x07界\x1b]8;;\x07",
    );
    const frame = try terminal.readFrame();

    var url_buf: [2048]u8 = undefined;
    const match = (try terminal.osc8LinkAt(0, 1, frame, &url_buf)).?;
    try std.testing.expectEqual(url_detector.LinkSpan{ .start_row = 0, .start_col = 0, .end_row = 0, .end_col = 3 }, match.span);
    try std.testing.expectEqualStrings("https://ziglang.org/docs", url_buf[0..match.url_len]);

    // Space between links and unsafe scheme must not resolve as clickable hyperlinks.
    try std.testing.expect((try terminal.osc8LinkAt(0, 4, frame, &url_buf)) == null);
    try std.testing.expect((try terminal.osc8LinkAt(0, 6, frame, &url_buf)) == null);

    // Wide CJK glyph tail cell (col 10) still maps back to the wide OSC 8 span (cols 9..10).
    const wide_match = (try terminal.osc8LinkAt(0, 10, frame, &url_buf)).?;
    try std.testing.expectEqual(url_detector.LinkSpan{ .start_row = 0, .start_col = 9, .end_row = 0, .end_col = 10 }, wide_match.span);
    try std.testing.expectEqualStrings("file:///C:/repo/a.txt", url_buf[0..wide_match.url_len]);
}

test "OSC 8 uses one span across soft wraps, including wide tails, but never across a hard break" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(8, 5, 8, 16);
    const url = "https://example.com/target";
    try terminal.feedOutput("> \x1b]8;;" ++ url ++ "\x07abcde界123456789ab\x1b]8;;\x07?\r\n" ++
        "\x1b]8;;" ++ url ++ "\x07abcdefgh\r\nijkl\x1b]8;;\x07");
    const frame = try terminal.readFrame();
    const expected: url_detector.LinkSpan = .{ .start_row = 0, .start_col = 2, .end_row = 2, .end_col = 4 };
    var buffer: [2048]u8 = undefined;
    for ([_][2]u16{ .{ 0, 2 }, .{ 1, 0 }, .{ 1, 1 }, .{ 2, 4 } }) |pos| {
        const link = (try terminal.osc8LinkAt(pos[0], pos[1], frame, &buffer)).?;
        try std.testing.expectEqual(expected, link.span);
        try std.testing.expectEqualStrings(url, buffer[0..link.url_len]);
    }
    try std.testing.expect((try terminal.osc8LinkAt(2, 5, frame, null)) == null);
    const hard = (try terminal.osc8LinkAt(4, 0, frame, null)).?;
    try std.testing.expectEqual(url_detector.LinkSpan{ .start_row = 4, .start_col = 0, .end_row = 4, .end_col = 3 }, hard.span);
    try std.testing.expectEqual(expected, (try terminal.hoverLinkAt(1, 0, frame)).?);
    try terminal.feedOutput("\x1b[2;1H\x1b[2Kordinary");
    try std.testing.expect((try terminal.hoverLinkAt(1, 0, try terminal.readFrame())) == null);
}

test "hovering into OSC 8 takes priority over a previously hovered plain URL" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 4, 8, 16);
    const prefix = "https://example.com/";
    try terminal.feedOutput(prefix ++ "\x1b]8;;https://ziglang.org/\x07label\x1b]8;;\x07/rest");
    const frame = try terminal.readFrame();
    const plain = (try terminal.hoverLinkAt(0, 1, frame)).?;
    try std.testing.expectEqual(@as(u16, prefix.len + "label/rest".len - 1), plain.end_col);
    const explicit = (try terminal.hoverLinkAt(0, prefix.len, frame)).?;
    try std.testing.expectEqual(url_detector.LinkSpan{ .start_row = 0, .start_col = prefix.len, .end_row = 0, .end_col = prefix.len + "label".len - 1 }, explicit);
}

test "OSC 9 and OSC 777 desktop notifications raise attention while OSC 9;4 only reports progress" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 4, 8, 16);

    try terminal.feedOutput("\x1b]9;4;1;50\x07");
    try std.testing.expect(!terminal.program_status.takeAttention());
    try std.testing.expectEqual(.working, terminal.program_status.shellActivityState());
    try std.testing.expectEqual(.none, terminal.program_status.programStatus().state);

    try terminal.feedOutput("\x1b]9;Build finished\x07");
    try std.testing.expect(terminal.program_status.takeAttention());
    try std.testing.expect(!terminal.program_status.takeAttention());

    try terminal.feedOutput("\x1b]777;notify;Tests;All green\x07");
    try std.testing.expect(terminal.program_status.takeAttention());
}

test "XTVERSION, XTWINOPS size reports, and OSC 22 mouse shapes reflect terminal state" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    var replies: StatusReplyLog = .{};
    defer replies.bytes.deinit(std.testing.allocator);
    try terminal.attachResponseSink(.{ .context = &replies, .write = StatusReplyLog.write });
    try terminal.resize(90, 30, 10, 20);

    try terminal.feedOutput("\x1b[>q\x1b[18t\x1b[16t");
    try std.testing.expectEqualStrings("\x1bP>|Vex\x1b\\\x1b[8;30;90t\x1b[6;20;10t", replies.bytes.items);

    try std.testing.expectEqual(Terminal.PointerMouseShape.text, try terminal.mouseShape());
    try terminal.feedOutput("\x1b]22;pointer\x07");
    try std.testing.expectEqual(Terminal.PointerMouseShape.pointer, try terminal.mouseShape());
    try terminal.feedOutput("\x1b]22;\x07");
    try std.testing.expectEqual(Terminal.PointerMouseShape.text, try terminal.mouseShape());
}

test "SGR underline styles, underline colors and overline decode into terminal frames" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try terminal.resize(40, 4, 8, 16);
    try terminal.feedOutput(
        "\x1b[4:1m1\x1b[4:2m2\x1b[4:3m3\x1b[4:4m4\x1b[4:5m5\x1b[4:0m0" ++
            "\x1b[58;2;255;128;64;4:3mR\x1b[58;5;1mP\x1b[59mD\x1b[53mO\x1b[55mN",
    );
    const frame = try terminal.readFrame();
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.single, frame.cells.items[0].style.underline);
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.double, frame.cells.items[1].style.underline);
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.curly, frame.cells.items[2].style.underline);
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.dotted, frame.cells.items[3].style.underline);
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.dashed, frame.cells.items[4].style.underline);
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.none, frame.cells.items[5].style.underline);
    try std.testing.expectEqual(@as(u32, 0xff8040), frame.cells.items[6].style.underline_color);
    try std.testing.expectEqual(terminal_mod.UnderlineStyle.curly, frame.cells.items[6].style.underline);
    try std.testing.expectEqual(@as(u32, 0xff5a5a), frame.cells.items[7].style.underline_color);
    try std.testing.expectEqual(terminal_mod.no_underline_color, frame.cells.items[8].style.underline_color);
    try std.testing.expect(frame.cells.items[9].style.overline);
    try std.testing.expect(!frame.cells.items[10].style.overline);
}

test "DEC 1007 alternate scroll mode defaults on, toggles cleanly and tracks DECCKM arrow encoding" {
    const api = try binding.Api.load();
    var terminal = try Terminal.init(std.testing.allocator, &api);
    defer terminal.deinit();
    try std.testing.expect(try terminal.alternateScroll());
    try terminal.feedOutput("\x1b[?1007l");
    try std.testing.expect(!try terminal.alternateScroll());
    try terminal.feedOutput("\x1b[?1007h");
    try std.testing.expect(try terminal.alternateScroll());

    try terminal.feedOutput("\x1b[?1049h");
    try std.testing.expect(try terminal.isAlternateScreen());
    var key_buf: [32]u8 = undefined;
    try std.testing.expectEqualStrings("\x1b[A", (try terminal.encodeKey(0x26, 0, &key_buf)).?);
    try std.testing.expectEqualStrings("\x1b[B", (try terminal.encodeKey(0x28, 0, &key_buf)).?);
    try terminal.feedOutput("\x1b[?1h");
    try std.testing.expectEqualStrings("\x1bOA", (try terminal.encodeKey(0x26, 0, &key_buf)).?);
    try std.testing.expectEqualStrings("\x1bOB", (try terminal.encodeKey(0x28, 0, &key_buf)).?);
}
