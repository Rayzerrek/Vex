#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

// ConPTY's input engine consumes APC, DCS, OSC, DECRPM, XTWINOPS, Mode 2048,
// and Kitty keyboard replies instead of delivering them to the child. Win32
// key records deliver the literal reply bytes to VT-input clients untouched,
// while leaving DSR CPR (CSI ... R) and DA (CSI ... c) for ConPTY itself.
inline bool needsConptyWin32ReplyEncoding(const uint8_t* bytes, size_t length) {
    if (!bytes || length < 2 || bytes[0] != 0x1b) return false;
    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] > 127) return false;
    }
    switch (bytes[1]) {
    case '_':
    case 'P':
    case ']':
        return true;
    case '[': {
        if (length < 3) return false;
        const uint8_t finalByte = bytes[length - 1];
        if (finalByte == 't' || finalByte == 'u') return true;
        return length >= 4 && bytes[length - 2] == '$' && finalByte == 'y';
    }
    default:
        return false;
    }
}

// Win32 key records deliver the literal reply characters to the child instead
// of parsing them as another control sequence.
inline size_t encodeConptyGraphicsReply(const uint8_t* bytes, size_t length, uint8_t* output, size_t capacity) {
    if (!bytes || !output || !length || length > capacity / 20) return 0;
    for (size_t i = 0; i < length; ++i) if (bytes[i] > 127) return 0;
    size_t used = 0;
    for (size_t i = 0; i < length; ++i) {
        const int count = snprintf(reinterpret_cast<char*>(output + used), capacity - used, "\x1b[0;0;%u;1;0;1_", (unsigned)bytes[i]);
        if (count <= 0 || (size_t)count >= capacity - used) return 0;
        used += (size_t)count;
    }
    return used;
}
