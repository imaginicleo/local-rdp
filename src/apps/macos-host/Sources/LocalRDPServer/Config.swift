import Foundation
import ObjCBridge

struct ServerConfig: Codable {
    var port: UInt16 = UInt16(LRDP_DEFAULT_PORT)
    var rdpPort: UInt16 = 3389
    var rdpUsername: String = "macuser"
    var rdpPassword: String = "changeme"
    var rdpCertPath: String = (NSHomeDirectory() as NSString).appendingPathComponent("code/local-rdp/build/certs/rdp_tls.p12")
    var rdpCertPass: String = "localrdp-tls"
    var codec: String = "auto"         // "auto" (prefers H.265/HEVC -> H.264), "hevc", "h264"
    var profile: String = "smooth"     // "smooth" | "sharp" | "compact"
    var defaultWidth: UInt32 = 2560
    var defaultHeight: UInt32 = 1440
    var defaultScale: UInt32 = 1
    var defaultFps: UInt32 = 60
    var defaultBitrateMbps: UInt32 = 40
    var quant: UInt8 = 22              // 18 (sharp) .. 28 (compact)
    var maxInFlightFrames: UInt32 = 8
    var forceVirtual: Bool = false
    var autoShortcutMapping: Bool = true
    var swapCtrlCmd: Bool = false
    var swapWinAlt: Bool? = true           // Physical Mac layout on Win keyboard: Ctrl->Control, Win->Option, Alt->Command
    var enableAudio: Bool = true

    var isSwapWinAltEnabled: Bool { swapWinAlt ?? true }
    var hideRdpClientCursor: Bool = false
    var enableHiDPI: Bool? = true          // Pseudo-Retina HiDPI supersampling for 2K/4K virtual displays
    var hidpiScalePercent: UInt32? = 125   // Default 125% (2K -> 2048x1152 HiDPI, 4K -> 3072x1728 or client DPI)
    var scrollPixelsPerNotch: Double? = 96.0 // Matches Windows default 3-line (~100px) scroll wheel feel

    var isHiDPIEnabled: Bool { enableHiDPI ?? true }
    var effectiveScrollPixelsPerNotch: Double {
        let v = scrollPixelsPerNotch ?? 96.0
        return max(12.0, min(300.0, v))
    }
    var effectiveHiDPIScalePercent: UInt32 {
        let v = hidpiScalePercent ?? 125
        return max(100, min(200, v))
    }

    var defaultBitrateBps: UInt32 {
        return max(2, min(250, defaultBitrateMbps)) * 1_000_000
    }

    mutating func applyProfile(_ name: String) {
        profile = name.lowercased()
        switch profile {
        case "sharp":
            defaultBitrateMbps = 80
            quant = 18
            maxInFlightFrames = 8
        case "compact":
            defaultBitrateMbps = 15
            quant = 26
            maxInFlightFrames = 8
        default: // "smooth"
            defaultBitrateMbps = 35
            quant = 22
            maxInFlightFrames = 8
        }
    }

    static func load() -> ServerConfig {
        let defaultConfigPath = (NSHomeDirectory() as NSString).appendingPathComponent("code/local-rdp/rdp_config.json")
        let args = CommandLine.arguments
        var configPath = defaultConfigPath
        for i in 1..<args.count where args[i] == "--config" && i + 1 < args.count {
            configPath = args[i + 1]
        }

        var cfg = ServerConfig()
        let fm = FileManager.default
        if fm.fileExists(atPath: configPath),
           let data = try? Data(contentsOf: URL(fileURLWithPath: configPath)),
           let decoded = try? JSONDecoder().decode(ServerConfig.self, from: data) {
            cfg = decoded
        } else {
            let enc = JSONEncoder()
            enc.outputFormatting = [.prettyPrinted, .sortedKeys]
            if let data = try? enc.encode(cfg) {
                try? data.write(to: URL(fileURLWithPath: configPath))
            }
        }

        // CLI overrides
        var i = 1
        while i < args.count {
            switch args[i] {
            case "--port":
                if i + 1 < args.count, let v = UInt16(args[i + 1]) { cfg.port = v; i += 1 }
            case "--rdp-port":
                if i + 1 < args.count, let v = UInt16(args[i + 1]) { cfg.rdpPort = v; i += 1 }
            case "--rdp-user":
                if i + 1 < args.count { cfg.rdpUsername = args[i + 1]; i += 1 }
            case "--rdp-pass":
                if i + 1 < args.count { cfg.rdpPassword = args[i + 1]; i += 1 }
            case "--codec":
                if i + 1 < args.count { cfg.codec = args[i + 1].lowercased(); i += 1 }
            case "--profile":
                if i + 1 < args.count { cfg.applyProfile(args[i + 1]); i += 1 }
            case "--width":
                if i + 1 < args.count, let v = UInt32(args[i + 1]) { cfg.defaultWidth = v; i += 1 }
            case "--height":
                if i + 1 < args.count, let v = UInt32(args[i + 1]) { cfg.defaultHeight = v; i += 1 }
            case "--scale":
                if i + 1 < args.count, let v = UInt32(args[i + 1]) { cfg.defaultScale = v; i += 1 }
            case "--fps":
                if i + 1 < args.count, let v = UInt32(args[i + 1]) { cfg.defaultFps = v; i += 1 }
            case "--bitrate":
                if i + 1 < args.count, let v = UInt32(args[i + 1]) {
                    cfg.defaultBitrateMbps = v > 1000 ? (v / 1_000_000) : v
                    i += 1
                }
            case "--virtual":
                cfg.forceVirtual = true
            case "--swap-ctrl-cmd":
                cfg.swapCtrlCmd = true
            case "--no-auto-shortcuts":
                cfg.autoShortcutMapping = false
            case "--no-audio":
                cfg.enableAudio = false
            default:
                break
            }
            i += 1
        }
        return cfg
    }
}
