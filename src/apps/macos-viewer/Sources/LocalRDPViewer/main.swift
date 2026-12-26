import Foundation
import AppKit
import MetalKit

// CLI options: --host <ip> --port <3399> --codec <hevc|h264> --benchmark <sec>
var host = "127.0.0.1"
var port: UInt16 = 3399
var codec: UInt32 = Proto.codecHEVC
var benchmarkSec: Double = 0.0

let args = CommandLine.arguments
var idx = 1
while idx < args.count {
    switch args[idx] {
    case "--host": if idx + 1 < args.count { host = args[idx + 1]; idx += 1 }
    case "--port": if idx + 1 < args.count, let p = UInt16(args[idx + 1]) { port = p; idx += 1 }
    case "--codec":
        if idx + 1 < args.count {
            codec = (args[idx + 1].lowercased() == "h264") ? Proto.codecH264 : Proto.codecHEVC
            idx += 1
        }
    case "--benchmark": if idx + 1 < args.count, let b = Double(args[idx + 1]) { benchmarkSec = b; idx += 1 }
    default: break
    }
    idx += 1
}

if benchmarkSec > 0.0 {
    // Headless automated verification mode (Mac -> Windows end-to-end test!)
    let net = ViewerNetClient()
    let dec = MacVideoDecoder()
    var rxFrames = 0
    var decFrames = 0
    var rxBytes = 0
    var lastRttMs = 0.0
    var lastDecMs = 0.0
    var streamW: UInt32 = 0
    var streamH: UInt32 = 0
    let lock = NSLock()

    dec.onDecodedFrame = { _, decMs in
        lock.lock(); decFrames += 1; lastDecMs = decMs; lock.unlock()
    }
    net.onServerHello = { h in
        lock.lock(); streamW = h.width; streamH = h.height; lock.unlock()
        print("[MacViewer] ServerHello \(h.width)x\(h.height)@\(h.fps)fps codec=\(h.codec)")
    }
    net.onVideoFrame = { f in
        lock.lock(); rxFrames += 1; rxBytes += f.annexB.count; lock.unlock()
        dec.decode(annexB: f.annexB, isHevc: (f.flags & Proto.frameFlagHevc) != 0)
    }
    net.onPong = { clientTs in
        let rtt = Double(Proto.nowUs() - clientTs) / 1000.0
        lock.lock(); lastRttMs = rtt; lock.unlock()
    }

    guard net.connect(host: host, port: port) else {
        fputs("[MacViewer] Failed to connect to \(host):\(port)\n", stderr)
        exit(2)
    }
    net.sendClientHello(width: 0, height: 0, fps: 60, bitrate: 120_000_000, codec: codec, enableAudio: true)
    net.sendPing()

    // Gently wiggle mouse to trigger live Windows DXGI frames & verify SendInput path
    for k in 0..<6 {
        usleep(120_000)
        net.sendMouseMove(nx: 0.45 + Float(k) * 0.01, ny: 0.5)
    }
    let rem = max(0.2, benchmarkSec - 0.72)
    usleep(UInt32(rem * 1_000_000))
    net.disconnect()

    lock.lock()
    print(String(format: "[MacViewer Benchmark] stream=%ux%u rx=%d decoded=%d bytes=%d rtt=%.2fms dec=%.2fms",
                 streamW, streamH, rxFrames, decFrames, rxBytes, lastRttMs, lastDecMs))
    lock.unlock()
    exit(decFrames > 0 ? 0 : 1)
}

// Native Cocoa + Metal GUI Viewer Window
final class ViewerMTKView: MTKView {
    weak var net: ViewerNetClient?

    override var acceptsFirstResponder: Bool { true }

    private func normPoint(_ ev: NSEvent) -> (Float, Float) {
        let p = convert(ev.locationInWindow, from: nil)
        let nx = Float(max(0.0, min(1.0, p.x / max(1.0, bounds.width))))
        let ny = Float(max(0.0, min(1.0, 1.0 - p.y / max(1.0, bounds.height))))
        return (nx, ny)
    }

    override func mouseMoved(with event: NSEvent) {
        let (nx, ny) = normPoint(event); net?.sendMouseMove(nx: nx, ny: ny)
    }
    override func mouseDragged(with event: NSEvent) { mouseMoved(with: event) }
    override func mouseDown(with event: NSEvent) {
        let (nx, ny) = normPoint(event); net?.sendMouseButton(nx: nx, ny: ny, button: 0, down: true)
    }
    override func mouseUp(with event: NSEvent) {
        let (nx, ny) = normPoint(event); net?.sendMouseButton(nx: nx, ny: ny, button: 0, down: false)
    }
    override func rightMouseDown(with event: NSEvent) {
        let (nx, ny) = normPoint(event); net?.sendMouseButton(nx: nx, ny: ny, button: 1, down: true)
    }
    override func rightMouseUp(with event: NSEvent) {
        let (nx, ny) = normPoint(event); net?.sendMouseButton(nx: nx, ny: ny, button: 1, down: false)
    }
    override func scrollWheel(with event: NSEvent) {
        let (nx, ny) = normPoint(event)
        net?.sendMouseWheel(nx: nx, ny: ny, dx: Int32(event.scrollingDeltaX * 12), dy: Int32(event.scrollingDeltaY * 12))
    }
    override func keyDown(with event: NSEvent) {
        if let m = MacToWinKeyMap.map(event.keyCode) {
            net?.sendKey(scan: m.scan, vk: 0, flags: 1 | (m.ext ? 2 : 0))
        } else if let chars = event.characters {
            for u in chars.utf16 {
                net?.sendUnicode(u, down: true); net?.sendUnicode(u, down: false)
            }
        }
    }
    override func keyUp(with event: NSEvent) {
        if let m = MacToWinKeyMap.map(event.keyCode) {
            net?.sendKey(scan: m.scan, vk: 0, flags: m.ext ? 2 : 0)
        }
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)

let window = NSWindow(
    contentRect: NSRect(x: 100, y: 100, width: 1600, height: 900),
    styleMask: [.titled, .closable, .resizable, .miniaturizable],
    backing: .buffered, defer: false
)
window.title = "LocalRDP Viewer (Mac -> Windows: \(host):\(port))"
window.acceptsMouseMovedEvents = true

let mtkView = ViewerMTKView(frame: window.contentView!.bounds)
mtkView.autoresizingMask = [.width, .height]
window.contentView = mtkView

let renderer = MetalVideoRenderer(mtkView: mtkView)
let decoder = MacVideoDecoder()
let audio = MacAudioPlayer()
let net = ViewerNetClient()
mtkView.net = net

decoder.onDecodedFrame = { pb, _ in renderer?.updateFrame(pb, in: mtkView) }
net.onVideoFrame = { f in decoder.decode(annexB: f.annexB, isHevc: (f.flags & Proto.frameFlagHevc) != 0) }
net.onAudioPcm = { pcm in audio.pushPcm(pcm) }

audio.start()
if net.connect(host: host, port: port) {
    net.sendClientHello(width: 0, height: 0, fps: 60, bitrate: 120_000_000, codec: codec, enableAudio: true)
    net.sendPing()
}

window.makeKeyAndOrderFront(nil)
window.makeFirstResponder(mtkView)
app.activate(ignoringOtherApps: true)
app.run()
