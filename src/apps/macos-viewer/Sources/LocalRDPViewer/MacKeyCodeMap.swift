import Foundation

/// Maps macOS virtual keyCodes -> Windows PS/2 Set-1 scancodes + extended flag.
enum MacToWinKeyMap {
    static func map(_ macKey: UInt16) -> (scan: UInt16, ext: Bool)? {
        switch macKey {
        case 0x35: return (0x01, false) // Esc
        case 0x12: return (0x02, false) // 1
        case 0x13: return (0x03, false) // 2
        case 0x14: return (0x04, false) // 3
        case 0x15: return (0x05, false) // 4
        case 0x17: return (0x06, false) // 5
        case 0x16: return (0x07, false) // 6
        case 0x1A: return (0x08, false) // 7
        case 0x1C: return (0x09, false) // 8
        case 0x19: return (0x0A, false) // 9
        case 0x1D: return (0x0B, false) // 0
        case 0x1B: return (0x0C, false) // -
        case 0x18: return (0x0D, false) // =
        case 0x33: return (0x0E, false) // Backspace
        case 0x30: return (0x0F, false) // Tab
        case 0x0C: return (0x10, false) // Q
        case 0x0D: return (0x11, false) // W
        case 0x0E: return (0x12, false) // E
        case 0x0F: return (0x13, false) // R
        case 0x11: return (0x14, false) // T
        case 0x10: return (0x15, false) // Y
        case 0x20: return (0x16, false) // U
        case 0x22: return (0x17, false) // I
        case 0x1F: return (0x18, false) // O
        case 0x23: return (0x19, false) // P
        case 0x21: return (0x1A, false) // [
        case 0x1E: return (0x1B, false) // ]
        case 0x24: return (0x1C, false) // Enter
        case 0x3B: return (0x1D, false) // Left Control -> Ctrl
        case 0x00: return (0x1E, false) // A
        case 0x01: return (0x1F, false) // S
        case 0x02: return (0x20, false) // D
        case 0x03: return (0x21, false) // F
        case 0x05: return (0x22, false) // G
        case 0x04: return (0x23, false) // H
        case 0x26: return (0x24, false) // J
        case 0x28: return (0x25, false) // K
        case 0x25: return (0x26, false) // L
        case 0x29: return (0x27, false) // ;
        case 0x27: return (0x28, false) // '
        case 0x32: return (0x29, false) // `
        case 0x38: return (0x2A, false) // Left Shift
        case 0x2A: return (0x2B, false) // \
        case 0x06: return (0x2C, false) // Z
        case 0x07: return (0x2D, false) // X
        case 0x08: return (0x2E, false) // C
        case 0x09: return (0x2F, false) // V
        case 0x0B: return (0x30, false) // B
        case 0x2D: return (0x31, false) // N
        case 0x2E: return (0x32, false) // M
        case 0x2B: return (0x33, false) // ,
        case 0x2F: return (0x34, false) // .
        case 0x2C: return (0x35, false) // /
        case 0x3C: return (0x36, false) // Right Shift
        case 0x3A: return (0x38, false) // Left Option -> Alt
        case 0x31: return (0x39, false) // Space
        case 0x39: return (0x3A, false) // CapsLock
        case 0x37: return (0x5B, true)  // Left Command -> Win
        case 0x36: return (0x5C, true)  // Right Command -> RWin
        case 0x3D: return (0x38, true)  // Right Option -> RAlt
        case 0x3E: return (0x1D, true)  // Right Control -> RCtrl
        case 0x7E: return (0x48, true)  // Up
        case 0x7D: return (0x50, true)  // Down
        case 0x7B: return (0x4B, true)  // Left
        case 0x7C: return (0x4D, true)  // Right
        case 0x75: return (0x53, true)  // Forward Delete
        default:   return nil
        }
    }
}
