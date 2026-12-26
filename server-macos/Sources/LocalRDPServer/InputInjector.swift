import Foundation
import CoreGraphics
import ObjCBridge

final class InputInjector {
    private let lock = NSLock()
    private var displayID: CGDirectDisplayID
    private var swapCtrlCmd: Bool
    private var swapWinAlt: Bool
    private var autoShortcutMapping: Bool
    private var scrollPixelsPerNotch: Double

    private var pressedButtons: Set<UInt8> = []
    private var pressedKeys: Set<CGKeyCode> = []
    private var activeFlags: CGEventFlags = []
    private var highSurrogate: UInt16 = 0

    private var lastClickTimeUs: UInt64 = 0
    private var lastClickPos: CGPoint = .zero
    private var lastClickButton: UInt8 = 255
    private var clickCount: Int64 = 1

    private let eventSource: CGEventSource?

    // Windows Ctrl+<key> -> macOS Cmd+<key> common editing/browser shortcuts (preserves Ctrl+Space for Chinese IME!)
    private static let smartShortcutKeys: Set<CGKeyCode> = [
        0x00, // A
        0x08, // C
        0x09, // V
        0x07, // X
        0x06, // Z
        0x10, // Y
        0x03, // F
        0x01, // S
        0x0D, // W
        0x11, // T
        0x0F, // R
        0x2D, // N
        0x23, // P
        0x25, // L
        0x0C, // Q
        0x18, // =/+
        0x1B, // -
        0x1D, // 0
    ]

    init(displayID: CGDirectDisplayID, swapCtrlCmd: Bool, swapWinAlt: Bool = true, autoShortcutMapping: Bool = true, scrollPixelsPerNotch: Double = 96.0) {
        self.displayID = displayID
        self.swapCtrlCmd = swapCtrlCmd
        self.swapWinAlt = swapWinAlt
        self.autoShortcutMapping = autoShortcutMapping
        self.scrollPixelsPerNotch = scrollPixelsPerNotch
        self.eventSource = CGEventSource(stateID: .hidSystemState)
    }

    func updateDisplay(_ newDisplayID: CGDirectDisplayID) {
        lock.lock(); displayID = newDisplayID; lock.unlock()
    }

    func setSwapCtrlCmd(_ swap: Bool) {
        lock.lock(); swapCtrlCmd = swap; lock.unlock()
    }

    private func mapNormalizedPoint(normX: Float, normY: Float) -> CGPoint {
        let bounds = CGDisplayBounds(displayID)
        let cx = max(0.0, min(1.0, Double(normX)))
        let cy = max(0.0, min(1.0, Double(normY)))
        return CGPoint(
            x: bounds.origin.x + cx * max(1.0, bounds.size.width - 1.0),
            y: bounds.origin.y + cy * max(1.0, bounds.size.height - 1.0)
        )
    }

    func handleMouseMove(normX: Float, normY: Float) {
        lock.lock()
        let pt = mapNormalizedPoint(normX: normX, normY: normY)
        let flags = activeFlags
        let eventType: CGEventType
        let mouseBtn: CGMouseButton
        if pressedButtons.contains(UInt8(LRDP_MOUSE_LEFT.rawValue)) {
            eventType = .leftMouseDragged; mouseBtn = .left
        } else if pressedButtons.contains(UInt8(LRDP_MOUSE_RIGHT.rawValue)) {
            eventType = .rightMouseDragged; mouseBtn = .right
        } else if pressedButtons.contains(UInt8(LRDP_MOUSE_MIDDLE.rawValue)) {
            eventType = .otherMouseDragged; mouseBtn = .center
        } else {
            eventType = .mouseMoved; mouseBtn = .left
        }
        lock.unlock()

        if let ev = CGEvent(mouseEventSource: eventSource, mouseType: eventType, mouseCursorPosition: pt, mouseButton: mouseBtn) {
            ev.flags = flags
            ev.post(tap: .cghidEventTap)
        }
    }

    func handleMouseButton(normX: Float, normY: Float, button: UInt8, down: Bool, explicitClickCount: UInt32) {
        lock.lock()
        let pt = mapNormalizedPoint(normX: normX, normY: normY)
        let flags = activeFlags
        let now = monotonicTimeUs()

        if down {
            pressedButtons.insert(button)
            if explicitClickCount > 0 {
                clickCount = Int64(explicitClickCount)
            } else {
                let dt = now >= lastClickTimeUs ? (now - lastClickTimeUs) : 1_000_000
                if button == lastClickButton && dt < 450_000 && abs(pt.x - lastClickPos.x) <= 6.0 && abs(pt.y - lastClickPos.y) <= 6.0 {
                    clickCount = min(clickCount + 1, 3)
                } else {
                    clickCount = 1
                }
            }
            lastClickTimeUs = now
            lastClickPos = pt
            lastClickButton = button
        } else {
            pressedButtons.remove(button)
        }
        let currentClickCount = clickCount
        lock.unlock()

        let eventType: CGEventType
        let cgBtn: CGMouseButton
        var otherButtonNumber: Int64? = nil
        switch button {
        case UInt8(LRDP_MOUSE_LEFT.rawValue):   eventType = down ? .leftMouseDown : .leftMouseUp; cgBtn = .left
        case UInt8(LRDP_MOUSE_RIGHT.rawValue):  eventType = down ? .rightMouseDown : .rightMouseUp; cgBtn = .right
        case UInt8(LRDP_MOUSE_MIDDLE.rawValue): eventType = down ? .otherMouseDown : .otherMouseUp; cgBtn = .center; otherButtonNumber = 2
        case UInt8(LRDP_MOUSE_X1.rawValue):     eventType = down ? .otherMouseDown : .otherMouseUp; cgBtn = .center; otherButtonNumber = 3
        case UInt8(LRDP_MOUSE_X2.rawValue):     eventType = down ? .otherMouseDown : .otherMouseUp; cgBtn = .center; otherButtonNumber = 4
        default: return
        }

        if let ev = CGEvent(mouseEventSource: eventSource, mouseType: eventType, mouseCursorPosition: pt, mouseButton: cgBtn) {
            ev.flags = flags
            ev.setIntegerValueField(.mouseEventClickState, value: currentClickCount)
            if let num = otherButtonNumber { ev.setIntegerValueField(.mouseEventButtonNumber, value: num) }
            ev.post(tap: .cghidEventTap)
        }
    }

    func handleMouseWheel(normX: Float, normY: Float, deltaX: Int32, deltaY: Int32) {
        lock.lock()
        let pt = mapNormalizedPoint(normX: normX, normY: normY)
        let flags = activeFlags
        lock.unlock()

        if let moveEv = CGEvent(mouseEventSource: eventSource, mouseType: .mouseMoved, mouseCursorPosition: pt, mouseButton: .left) {
            moveEv.flags = flags
            moveEv.post(tap: .cghidEventTap)
        }
        let pxPerNotch = scrollPixelsPerNotch
        let pxY = Int32((Double(deltaY) / 120.0) * pxPerNotch)
        let pxX = Int32((-Double(deltaX) / 120.0) * pxPerNotch)
        if pxY == 0 && pxX == 0 { return }

        if let ev = CGEvent(scrollWheelEvent2Source: eventSource, units: .pixel, wheelCount: 2, wheel1: pxY, wheel2: pxX, wheel3: 0) {
            ev.flags = flags
            ev.post(tap: .cghidEventTap)
        }
    }

    func handleKeyEvent(scanCode: UInt16, vkCode: UInt16, flags: UInt32) {
        let isDown = (flags & LRDP_KEY_FLAG_DOWN) != 0
        let isExtended = (flags & LRDP_KEY_FLAG_EXTENDED) != 0

        lock.lock()
        let swap = swapCtrlCmd
        let winAlt = swapWinAlt
        let smartMap = autoShortcutMapping
        guard let keyCode = KeyCodeMap.macKeyCode(scanCode: scanCode, vkCode: vkCode, extended: isExtended, swapCtrlCmd: swap, swapWinAlt: winAlt) else {
            lock.unlock()
            return
        }

        if isDown { pressedKeys.insert(keyCode) } else { pressedKeys.remove(keyCode) }

        var newFlags: CGEventFlags = []
        if pressedKeys.contains(KeyCodeMap.kVK_Shift) || pressedKeys.contains(KeyCodeMap.kVK_RightShift) { newFlags.insert(.maskShift) }
        if pressedKeys.contains(KeyCodeMap.kVK_Control) || pressedKeys.contains(KeyCodeMap.kVK_RightControl) { newFlags.insert(.maskControl) }
        if pressedKeys.contains(KeyCodeMap.kVK_Option) || pressedKeys.contains(KeyCodeMap.kVK_RightOption) { newFlags.insert(.maskAlternate) }
        if pressedKeys.contains(KeyCodeMap.kVK_Command) || pressedKeys.contains(KeyCodeMap.kVK_RightCommand) { newFlags.insert(.maskCommand) }
        activeFlags = newFlags
        var postFlags = activeFlags

        // Smart Windows-to-macOS shortcut translation (Ctrl+C/V/... -> Cmd+...) only when NOT in native Mac physical layout
        if smartMap && !swap && !winAlt && postFlags.contains(.maskControl) && !postFlags.contains(.maskCommand) &&
            InputInjector.smartShortcutKeys.contains(keyCode) {
            postFlags.remove(.maskControl)
            postFlags.insert(.maskCommand)
        }
        lock.unlock()

        if KeyCodeMap.modifierFlag(for: keyCode) != nil {
            if let ev = CGEvent(keyboardEventSource: eventSource, virtualKey: keyCode, keyDown: isDown) {
                ev.type = .flagsChanged
                ev.flags = postFlags
                ev.post(tap: .cghidEventTap)
            }
        } else {
            if let ev = CGEvent(keyboardEventSource: eventSource, virtualKey: keyCode, keyDown: isDown) {
                ev.flags = postFlags
                ev.post(tap: .cghidEventTap)
            }
        }
    }

    /// Injects committed UTF-16 Unicode characters (Chinese IME, CJK punctuation, emoji surrogate pairs).
    func handleUnicodeEvent(utf16Unit: UInt16, down: Bool) {
        guard down else { return }

        lock.lock()
        var units: [UniChar] = []
        if utf16Unit >= 0xD800 && utf16Unit <= 0xDBFF {
            highSurrogate = utf16Unit
            lock.unlock()
            return
        } else if utf16Unit >= 0xDC00 && utf16Unit <= 0xDFFF {
            let hi = highSurrogate
            highSurrogate = 0
            if hi != 0 {
                units = [hi, utf16Unit]
            } else {
                lock.unlock()
                return
            }
        } else {
            highSurrogate = 0
            units = [utf16Unit]
        }
        lock.unlock()

        // Map control characters to native macOS keys
        if units.count == 1 {
            let ctrlKey: CGKeyCode?
            switch units[0] {
            case 0x0008: ctrlKey = 0x33 // Backspace
            case 0x0009: ctrlKey = 0x30 // Tab
            case 0x000D, 0x000A: ctrlKey = 0x24 // Return
            case 0x001B: ctrlKey = 0x35 // Escape
            default: ctrlKey = nil
            }
            if let k = ctrlKey {
                if let kd = CGEvent(keyboardEventSource: eventSource, virtualKey: k, keyDown: true) { kd.post(tap: .cghidEventTap) }
                if let ku = CGEvent(keyboardEventSource: eventSource, virtualKey: k, keyDown: false) { ku.post(tap: .cghidEventTap) }
                return
            }
        }

        if let kd = CGEvent(keyboardEventSource: eventSource, virtualKey: 0, keyDown: true) {
            kd.keyboardSetUnicodeString(stringLength: units.count, unicodeString: units)
            kd.post(tap: .cghidEventTap)
        }
        if let ku = CGEvent(keyboardEventSource: eventSource, virtualKey: 0, keyDown: false) {
            ku.keyboardSetUnicodeString(stringLength: units.count, unicodeString: units)
            ku.post(tap: .cghidEventTap)
        }
    }

    func releaseAll() {
        lock.lock()
        let keys = Array(pressedKeys)
        let buttons = Array(pressedButtons)
        pressedKeys.removeAll()
        pressedButtons.removeAll()
        activeFlags = []
        highSurrogate = 0
        let pt = lastClickPos
        lock.unlock()

        for k in keys {
            if let ev = CGEvent(keyboardEventSource: eventSource, virtualKey: k, keyDown: false) {
                if KeyCodeMap.modifierFlag(for: k) != nil { ev.type = .flagsChanged }
                ev.flags = []
                ev.post(tap: .cghidEventTap)
            }
        }
        for b in buttons {
            let type: CGEventType
            let cgBtn: CGMouseButton
            switch b {
            case UInt8(LRDP_MOUSE_LEFT.rawValue): type = .leftMouseUp; cgBtn = .left
            case UInt8(LRDP_MOUSE_RIGHT.rawValue): type = .rightMouseUp; cgBtn = .right
            default: type = .otherMouseUp; cgBtn = .center
            }
            if let ev = CGEvent(mouseEventSource: eventSource, mouseType: type, mouseCursorPosition: pt, mouseButton: cgBtn) {
                ev.flags = []
                ev.post(tap: .cghidEventTap)
            }
        }
    }
}
