const std = @import("std");

/// Scroll in fractional rows; only crossing a row boundary invalidates the terminal snapshot.
/// Uses an analytical critically-damped spring so velocity carries across consecutive ticks.
pub const SmoothScroll = struct {
    from: f64 = 0,
    destination: f64 = 0,
    velocity: f64 = 0,
    response_ms: f64 = 105.0,
    started_ms: u64 = 0,
    settle_ms: u64 = 0,
    observed_row: u64 = 0,
    maximum: u64 = 0,
    initialized: bool = false,

    pub fn clear(self: *SmoothScroll) void {
        self.initialized = false;
    }
    pub fn synchronize(self: *SmoothScroll, row: u64, maximum: u64, now: u64) void {
        // External seeks, output pruning and screen changes must never be undone by a stale target.
        if (!self.initialized or row != self.observed_row or maximum != self.maximum) {
            self.* = .{ .from = @floatFromInt(row), .destination = @floatFromInt(row), .observed_row = row, .maximum = maximum, .started_ms = now, .initialized = true };
        }
    }
    fn computeSettleMs(disp: f64, vel: f64, response_ms: f64) u64 {
        if (@abs(disp) <= 0.002 and @abs(vel) <= 0.0002) return 0;
        const omega = 4.0 / @max(response_ms, 20.0);
        const c2 = vel + omega * disp;
        var ms: u64 = 16;
        while (ms < 800) : (ms += 8) {
            const dt: f64 = @floatFromInt(ms);
            const exp_t = @exp(-omega * dt);
            const pos_err = @abs((disp + c2 * dt) * exp_t);
            const cur_vel = @abs((vel - omega * c2 * dt) * exp_t);
            if (pos_err <= 0.002 and cur_vel <= 0.0002) return ms;
        }
        return 800;
    }
    pub fn sampleVelocity(self: SmoothScroll, now: u64) f64 {
        if (!self.initialized or self.settle_ms == 0) return 0;
        const elapsed = now -| self.started_ms;
        if (elapsed >= self.settle_ms) return 0;
        const dt: f64 = @floatFromInt(elapsed);
        const omega = 4.0 / @max(self.response_ms, 20.0);
        const disp = self.from - self.destination;
        const c2 = self.velocity + omega * disp;
        return (self.velocity - omega * c2 * dt) * @exp(-omega * dt);
    }
    pub fn sample(self: SmoothScroll, now: u64) f64 {
        if (!self.initialized or self.settle_ms == 0) return self.destination;
        const elapsed = now -| self.started_ms;
        if (elapsed >= self.settle_ms) return self.destination;
        const dt: f64 = @floatFromInt(elapsed);
        const omega = 4.0 / @max(self.response_ms, 20.0);
        const disp = self.from - self.destination;
        const c2 = self.velocity + omega * disp;
        const pos = self.destination + (disp + c2 * dt) * @exp(-omega * dt);
        return std.math.clamp(pos, 0, @as(f64, @floatFromInt(self.maximum)));
    }
    pub fn pending(self: SmoothScroll, now: u64) bool {
        return self.initialized and self.settle_ms > 0 and now -| self.started_ms < self.settle_ms and
            (self.from != self.destination or self.velocity != 0);
    }
    pub fn wheel(self: *SmoothScroll, delta: i32, units: u32, now: u64, animate: bool) void {
        const step = @as(f64, @floatFromInt(delta)) * @as(f64, @floatFromInt(@min(units, 1000))) / 120.0;
        const current = self.sample(now);
        const pending_delta = self.destination - current;
        const reverses = (step < 0 and pending_delta > 0) or (step > 0 and pending_delta < 0);
        const base = if (reverses) current else self.destination;
        const next = std.math.clamp(base + step, 0, @as(f64, @floatFromInt(self.maximum)));
        if (next == self.destination and (!reverses or current == next)) return;
        if (!animate) {
            self.from = next;
            self.destination = next;
            self.velocity = 0;
            self.settle_ms = 0;
            self.started_ms = now;
            return;
        }
        const cur_vel = if (reverses) 0.0 else self.sampleVelocity(now);
        self.from = current;
        self.destination = next;
        self.velocity = cur_vel;
        self.response_ms = if (@abs(delta) < 60) 65.0 else 105.0;
        self.started_ms = now;
        self.settle_ms = computeSettleMs(self.from - self.destination, self.velocity, self.response_ms);
    }
    pub fn position(self: *SmoothScroll, now: u64, animate: bool) f64 {
        if (!animate) {
            self.from = self.destination;
            self.velocity = 0;
            self.settle_ms = 0;
            return @floor(self.destination);
        }
        return self.sample(now);
    }
};

test "wheel scroll retains sub-row input, accumulates targets and reverses from visible position" {
    var scroll: SmoothScroll = .{};
    scroll.synchronize(100, 200, 0);
    scroll.wheel(-10, 3, 0, true);
    try std.testing.expectEqual(@as(f64, 99.75), scroll.destination);
    const middle = scroll.sample(50);
    try std.testing.expect(middle > 99.75 and middle < 100);
    scroll.wheel(-120, 3, 50, true);
    try std.testing.expectEqual(middle, scroll.sample(50));
    try std.testing.expectEqual(@as(f64, 96.75), scroll.destination);
    const reversed = scroll.sample(80);
    scroll.wheel(120, 3, 80, true);
    try std.testing.expectEqual(reversed, scroll.sample(80));
    try std.testing.expectApproxEqAbs(reversed + 3.0, scroll.destination, 0.0001);
    const settle_at = 80 + scroll.settle_ms;
    try std.testing.expectEqual(scroll.destination, scroll.sample(settle_at));
    try std.testing.expect(!scroll.pending(settle_at));
}

test "consecutive same-direction wheel ticks preserve velocity and settle cleanly" {
    var scroll: SmoothScroll = .{};
    scroll.synchronize(100, 200, 0);
    scroll.wheel(-120, 3, 0, true);
    const vel_before = scroll.sampleVelocity(40);
    try std.testing.expect(vel_before < 0);
    scroll.wheel(-120, 3, 40, true);
    try std.testing.expectApproxEqAbs(vel_before, scroll.sampleVelocity(40), 0.0001);
    try std.testing.expectEqual(@as(f64, 94.0), scroll.destination);
    const settle_at = 40 + scroll.settle_ms;
    try std.testing.expectEqual(@as(f64, 94.0), scroll.sample(settle_at));
    try std.testing.expect(!scroll.pending(settle_at));
}

test "external seeks, history changes, reduced motion and limits cannot leave stale scroll wakes" {
    var scroll: SmoothScroll = .{};
    scroll.synchronize(5, 20, 0);
    scroll.wheel(-12000, 3, 0, true);
    try std.testing.expectEqual(@as(f64, 0), scroll.destination);
    scroll.synchronize(20, 20, 10);
    try std.testing.expectEqual(@as(f64, 20), scroll.sample(10));
    try std.testing.expect(!scroll.pending(10));
    scroll.wheel(-120, 3, 20, true);
    try std.testing.expectEqual(@as(f64, 17), scroll.position(30, false));
    try std.testing.expect(!scroll.pending(30));
    scroll.synchronize(0, 0, 40);
    scroll.wheel(120, 3, 40, true);
    try std.testing.expect(!scroll.pending(40));
    scroll.clear();
    try std.testing.expect(!scroll.pending(40));
}
