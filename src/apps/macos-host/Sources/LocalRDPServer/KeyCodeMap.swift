import CoreGraphics

/// Maps Windows PS/2 Set-1 hardware scancodes (plus extended bit) to macOS virtual key codes (CGKeyCode).
/// Reference: Carbon/HIToolbox Events.h kVK_* constants.
enum KeyCodeMap {
    static let kVK_Command: CGKeyCode      = 0x37
    static let kVK_RightCommand: CGKeyCode = 0x36
    static let kVK_Shift: CGKeyCode        = 0x38
    static let kVK_RightShift: CGKeyCode   = 0x3C
    static let kVK_CapsLock: CGKeyCode     = 0x39
    static let kVK_Option: CGKeyCode       = 0x3A
    static let kVK_RightOption: CGKeyCode  = 0x3D
    static let kVK_Control: CGKeyCode      = 0x3B
    static let kVK_RightControl: CGKeyCode = 0x3E

    private static let standardScanMap: [UInt16: CGKeyCode] = [
        0x01: 0x35, // Escape
        0x02: 0x12, // 1
        0x03: 0x13, // 2
        0x04: 0x14, // 3
        0x05: 0x15, // 4
        0x06: 0x17, // 5
        0x07: 0x16, // 6
        0x08: 0x1A, // 7
        0x09: 0x1C, // 8
        0x0A: 0x19, // 9
        0x0B: 0x1D, // 0
        0x0C: 0x1B, // -
        0x0D: 0x18, // =
        0x0E: 0x33, // Backspace (Delete)
        0x0F: 0x30, // Tab
        0x10: 0x0C, // Q
        0x11: 0x0D, // W
        0x12: 0x0E, // E
        0x13: 0x0F, // R
        0x14: 0x11, // T
        0x15: 0x10, // Y
        0x16: 0x20, // U
        0x17: 0x22, // I
        0x18: 0x1F, // O
        0x19: 0x23, // P
        0x1A: 0x21, // [
        0x1B: 0x1E, // ]
        0x1C: 0x24, // Enter / Return
        0x1D: 0x3B, // Left Control
        0x1E: 0x00, // A
        0x1F: 0x01, // S
        0x20: 0x02, // D
        0x21: 0x03, // F
        0x22: 0x05, // G
        0x23: 0x04, // H
        0x24: 0x26, // J
        0x25: 0x28, // K
        0x26: 0x25, // L
        0x27: 0x29, // ;
        0x28: 0x27, // '
        0x29: 0x32, // `
        0x2A: 0x38, // Left Shift
        0x2B: 0x2A, // backslash
        0x2C: 0x06, // Z
        0x2D: 0x07, // X
        0x2E: 0x08, // C
        0x2F: 0x09, // V
        0x30: 0x0B, // B
        0x31: 0x2D, // N
        0x32: 0x2E, // M
        0x33: 0x2B, // ,
        0x34: 0x2F, // .
        0x35: 0x2C, // /
        0x36: 0x3C, // Right Shift
        0x37: 0x43, // Numpad *
        0x38: 0x3A, // Left Alt -> Option
        0x39: 0x31, // Space
        0x3A: 0x39, // CapsLock
        0x3B: 0x7A, // F1
        0x3C: 0x78, // F2
        0x3D: 0x63, // F3
        0x3E: 0x76, // F4
        0x3F: 0x60, // F5
        0x40: 0x61, // F6
        0x41: 0x62, // F7
        0x42: 0x64, // F8
        0x43: 0x65, // F9
        0x44: 0x6D, // F10
        0x45: 0x47, // NumLock / Clear
        0x47: 0x59, // Numpad 7
        0x48: 0x5B, // Numpad 8
        0x49: 0x5C, // Numpad 9
        0x4A: 0x4E, // Numpad -
        0x4B: 0x56, // Numpad 4
        0x4C: 0x57, // Numpad 5
        0x4D: 0x58, // Numpad 6
        0x4E: 0x45, // Numpad +
        0x4F: 0x53, // Numpad 1
        0x50: 0x54, // Numpad 2
        0x51: 0x55, // Numpad 3
        0x52: 0x52, // Numpad 0
        0x53: 0x41, // Numpad .
        0x56: 0x0A, // ISO section key
        0x57: 0x67, // F11
        0x58: 0x6F, // F12
    ]

    private static let extendedScanMap: [UInt16: CGKeyCode] = [
        0x1C: 0x4C, // Numpad Enter
        0x1D: 0x3E, // Right Control
        0x35: 0x4B, // Numpad /
        0x38: 0x3D, // Right Alt -> Right Option
        0x47: 0x73, // Home
        0x48: 0x7E, // Up Arrow
        0x49: 0x74, // Page Up
        0x4B: 0x7B, // Left Arrow
        0x4D: 0x7C, // Right Arrow
        0x4F: 0x77, // End
        0x50: 0x7D, // Down Arrow
        0x51: 0x79, // Page Down
        0x52: 0x72, // Insert -> Help
        0x53: 0x75, // Forward Delete
        0x5B: 0x37, // Left Win -> Left Command
        0x5C: 0x36, // Right Win -> Right Command
        0x5D: 0x6E, // Menu / Context
    ]

    static func macKeyCode(scanCode: UInt16, vkCode: UInt16, extended: Bool, swapCtrlCmd: Bool, swapWinAlt: Bool = false) -> CGKeyCode? {
        var code: CGKeyCode?
        if extended {
            code = extendedScanMap[scanCode]
        } else {
            code = standardScanMap[scanCode]
        }
        // Fallback by Windows VK for keys whose scancodes vary (e.g. Pause, LWin/RWin via synthetic events)
        if code == nil {
            switch vkCode {
            case 0x5B: code = kVK_Command
            case 0x5C: code = kVK_RightCommand
            case 0xA0: code = kVK_Shift
            case 0xA1: code = kVK_RightShift
            case 0xA2: code = kVK_Control
            case 0xA3: code = kVK_RightControl
            case 0xA4: code = kVK_Option
            case 0xA5: code = kVK_RightOption
            default: break
            }
        }
        guard var resolved = code else { return nil }
        if swapWinAlt {
            // Physical macOS order on Windows keyboard: [Ctrl][Win][Alt] -> [Control][Option][Command]
            switch resolved {
            case kVK_Command:      resolved = kVK_Option
            case kVK_Option:       resolved = kVK_Command
            case kVK_RightCommand: resolved = kVK_RightOption
            case kVK_RightOption:  resolved = kVK_RightCommand
            default: break
            }
        }
        if swapCtrlCmd {
            switch resolved {
            case kVK_Control: resolved = kVK_Command
            case kVK_Command: resolved = kVK_Control
            case kVK_RightControl: resolved = kVK_RightCommand
            case kVK_RightCommand: resolved = kVK_RightControl
            default: break
            }
        }
        return resolved
    }

    static func modifierFlag(for keyCode: CGKeyCode) -> CGEventFlags? {
        switch keyCode {
        case kVK_Shift, kVK_RightShift: return .maskShift
        case kVK_Control, kVK_RightControl: return .maskControl
        case kVK_Option, kVK_RightOption: return .maskAlternate
        case kVK_Command, kVK_RightCommand: return .maskCommand
        case kVK_CapsLock: return .maskAlphaShift
        default: return nil
        }
    }
}
