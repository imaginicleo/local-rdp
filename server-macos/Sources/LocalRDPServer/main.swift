import Foundation
import CoreGraphics
import ApplicationServices
import ObjCBridge

final class LocalRDPController: NSObject, NetworkServerDelegate, RDPTlsServerDelegate {
    private let config: ServerConfig
    private let virtualDisplay = VirtualDisplayManager()
    private let powerGuard = PowerAssertionGuard()
    private let server: NetworkServer
    private var rdpServer: RDPTlsServer?
    private var encoder: VideoEncoder!
    private var capturer: ScreenCapturer!
    private var injector: InputInjector
    private var clipboard: ClipboardSync!

    private let pipelineQueue = DispatchQueue(label: "com.localrdp.pipeline")
    private let encodeQueue = DispatchQueue(label: "com.localrdp.encode", qos: .userInteractive)
    private let encodeDepthLock = NSLock()
    private var pendingEncodeFrames: Int = 0
    private var currentFps: UInt32
    private var currentBitrate: UInt32
    private var activeCodec: EncoderCodec = .h264
    private var usingVirtualDisplay: Bool = false
    private var showNativeServerCursor: Bool = true
    private var expectedRdpWidth: UInt32 = 0
    private var expectedRdpHeight: UInt32 = 0
    private var lastStatTimeUs: UInt64 = monotonicTimeUs()
    private var statBytes: UInt64 = 0
    private var statFrames: UInt64 = 0

    init(config: ServerConfig) {
        self.config = config
        self.currentFps = config.defaultFps
        self.currentBitrate = config.defaultBitrateBps
        self.server = NetworkServer(port: config.port)
        self.injector = InputInjector(
            displayID: CGMainDisplayID(),
            swapCtrlCmd: config.swapCtrlCmd,
            swapWinAlt: config.isSwapWinAltEnabled,
            autoShortcutMapping: config.autoShortcutMapping,
            scrollPixelsPerNotch: config.effectiveScrollPixelsPerNotch
        )
        super.init()

        if config.rdpPort > 0 {
            let rdp = RDPTlsServer(
                port: config.rdpPort,
                username: config.rdpUsername,
                password: config.rdpPassword,
                codecPreference: config.codec,
                quant: config.quant,
                maxInFlightFrames: config.maxInFlightFrames,
                hideClientCursor: config.hideRdpClientCursor,
                p12Path: config.rdpCertPath,
                p12Password: config.rdpCertPass
            )
            rdp.delegate = self
            self.rdpServer = rdp
        }

        self.encoder = VideoEncoder { [weak self] frame in
            guard let self = self else { return }
            self.statFrames += 1
            self.statBytes += UInt64(frame.annexB.count)
            let now = monotonicTimeUs()
            if now - self.lastStatTimeUs >= 5_000_000 {
                let dt = Double(now - self.lastStatTimeUs) / 1_000_000.0
                let fps = Double(self.statFrames) / dt
                let mbps = (Double(self.statBytes) * 8.0 / dt) / 1_000_000.0
                if self.hasAnyActiveClient {
                    serverLog(String(format: "[Stats] %@ | %.1f fps | %.1f Mbps | last enc=%.2f ms | %ux%u",
                                     frame.codec.name, fps, mbps, Double(frame.encodeTimeUs) / 1000.0, frame.width, frame.height))
                }
                self.lastStatTimeUs = now
                self.statFrames = 0
                self.statBytes = 0
            }
            if self.server.hasActiveClient {
                self.server.sendVideoFrame(frame) { [weak self] in
                    self?.encoder.requestKeyframe()
                }
            }
            if let rdp = self.rdpServer, rdp.hasActiveClient {
                if self.expectedRdpWidth == 0 || (frame.width == self.expectedRdpWidth && frame.height == self.expectedRdpHeight) {
                    let rdpCodec: Int32 = frame.codec.isHevc ? 2 : 1
                    rdp.pushVideoAnnexB(frame.annexB, width: Int32(frame.width), height: Int32(frame.height),
                                        isKeyFrame: frame.isKeyFrame, codec: rdpCodec)
                }
            }
        }

        self.capturer = ScreenCapturer(
            onFrame: { [weak self] pixelBuffer, captureUs in
                guard let self = self else { return }
                guard self.hasAnyActiveClient else { return }
                self.encodeDepthLock.lock()
                if self.pendingEncodeFrames >= 2 {
                    self.encodeDepthLock.unlock()
                    return // Drop stale frame instead of building up queue latency
                }
                self.pendingEncodeFrames += 1
                self.encodeDepthLock.unlock()
                self.encodeQueue.async { [weak self] in
                    guard let self = self else { return }
                    self.encoder.encode(pixelBuffer: pixelBuffer, captureTimeUs: captureUs)
                    self.encodeDepthLock.lock()
                    self.pendingEncodeFrames = max(0, self.pendingEncodeFrames - 1)
                    self.encodeDepthLock.unlock()
                }
            },
            onAudioPcm: { [weak self] pcm in
                guard let self = self, self.config.enableAudio else { return }
                if self.server.hasActiveClient {
                    self.server.sendAudioPcm(pcm)
                }
                if let rdp = self.rdpServer, rdp.isAudioReady {
                    rdp.pushAudioPcm(pcm)
                }
            },
            onStreamError: { [weak self] _ in
                self?.pipelineQueue.asyncAfter(deadline: .now() + 1.0) {
                    self?.ensureDisplayAndCapture(width: nil, height: nil, scalePercent: nil, fps: nil, forceVirtual: false, codec: nil)
                }
            }
        )

        self.clipboard = ClipboardSync { [weak self] text in
            self?.server.sendClipboardText(text)
            self?.rdpServer?.pushClipboardText(text)
        }
        self.server.delegate = self
    }

    private var hasAnyActiveClient: Bool {
        return server.hasActiveClient || (rdpServer?.hasActiveClient ?? false)
    }

    private func onlinePhysicalDisplayCount() -> Int {
        var count: UInt32 = 0
        CGGetOnlineDisplayList(0, nil, &count)
        return Int(count)
    }

    func start() {
        let hasScreen = CGPreflightScreenCaptureAccess()
        let hasAX = AXIsProcessTrusted()
        serverLog("[Main] LocalRDPServer starting | profile=\(config.profile) codec=\(config.codec) bitrate=\(config.defaultBitrateMbps)Mbps audio=\(config.enableAudio) autoShortcuts=\(config.autoShortcutMapping)")
        serverLog("[Main] Permissions | ScreenRecording=\(hasScreen) Accessibility=\(hasAX) VirtualDisplaySupported=\(VirtualDisplayManager.isSupported())")

        _ = powerGuard.acquire(withReason: "LocalRDPServer active remote desktop")
        clipboard.start()

        ensureDisplayAndCapture(
            width: config.defaultWidth,
            height: config.defaultHeight,
            scalePercent: config.defaultScale == 2 ? 200 : 100,
            fps: config.defaultFps,
            forceVirtual: config.forceVirtual,
            codec: .h264
        )

        guard server.start() else {
            serverLog("[Main] FATAL: failed to start custom listener on :\(config.port)")
            exit(1)
        }
        if let rdp = rdpServer {
            if !rdp.start() {
                serverLog("[Main] WARNING: C++ RDP server failed to start on :\(config.rdpPort)")
            }
        }
    }

    private func computeVirtualDisplayMode(streamW: UInt32, streamH: UInt32, scalePercent: UInt32) -> (logicalW: UInt32, logicalH: UInt32, hiDPI: Bool) {
        let w = max(640, streamW) & ~1
        let h = max(480, streamH) & ~1
        guard config.isHiDPIEnabled else {
            let s: UInt32 = scalePercent >= 150 ? 2 : 1
            return ((w / s) & ~1, (h / s) & ~1, s == 2)
        }
        // For >= 2K displays, default to HiDPI supersampling (e.g. 2560x1440 @ 125% -> 2048x1152 2x Retina)
        let effScale: UInt32
        if scalePercent >= 125 {
            effScale = min(200, scalePercent)
        } else if w >= 2000 {
            effScale = config.effectiveHiDPIScalePercent
        } else {
            effScale = 100
        }
        if effScale > 100 {
            let logW = max(640, (w * 100 / effScale)) & ~1
            let logH = max(480, (h * 100 / effScale)) & ~1
            return (logW, logH, true)
        }
        return (w, h, false)
    }

    private func ensureDisplayAndCapture(width: UInt32?, height: UInt32?, scalePercent: UInt32?, fps: UInt32?, forceVirtual: Bool, codec: EncoderCodec?) {
        pipelineQueue.async { [weak self] in
            guard let self = self else { return }
            let targetFps = fps ?? self.currentFps
            self.currentFps = targetFps
            let targetCodec = codec ?? self.activeCodec
            self.activeCodec = targetCodec

            let onlineCount = self.onlinePhysicalDisplayCount()
            let needVirtual = forceVirtual || self.usingVirtualDisplay || onlineCount == 0

            var targetDisplayID: CGDirectDisplayID? = nil
            var capW: UInt32? = nil
            var capH: UInt32? = nil

            if needVirtual && VirtualDisplayManager.isSupported() {
                let streamW = (width ?? self.config.defaultWidth) & ~1
                let streamH = (height ?? self.config.defaultHeight) & ~1
                let reqScalePct = scalePercent ?? (self.config.defaultScale == 2 ? 200 : 100)
                let mode = self.computeVirtualDisplayMode(streamW: streamW, streamH: streamH, scalePercent: reqScalePct)
                let wantScaleFactor: UInt32 = mode.hiDPI ? 2 : 1

                if !self.virtualDisplay.isActive ||
                    self.virtualDisplay.logicalWidth != mode.logicalW ||
                    self.virtualDisplay.logicalHeight != mode.logicalH ||
                    self.virtualDisplay.scaleFactor != wantScaleFactor ||
                    abs(self.virtualDisplay.refreshRate - Double(targetFps)) > 0.5 {
                    let stopSem = DispatchSemaphore(value: 0)
                    Task {
                        await self.capturer.stop()
                        stopSem.signal()
                    }
                    stopSem.wait()
                    if self.virtualDisplay.createOrUpdate(withLogicalWidth: mode.logicalW,
                                                          logicalHeight: mode.logicalH,
                                                          hiDPI: mode.hiDPI,
                                                          refreshRate: Double(targetFps)) {
                        self.usingVirtualDisplay = true
                    }
                }
                if self.virtualDisplay.isActive {
                    targetDisplayID = self.virtualDisplay.displayID
                    // Always capture at exact client physical resolution (GPU hardware-downscales 2x Retina -> streamW x streamH!)
                    capW = streamW
                    capH = streamH
                }
            }

            let showServerCursor = (self.server.hasActiveClient && self.showNativeServerCursor) || self.config.hideRdpClientCursor
            let sem = DispatchSemaphore(value: 0)
            Task {
                do {
                    let info = try await self.capturer.start(
                        preferredDisplayID: targetDisplayID,
                        pixelWidth: capW,
                        pixelHeight: capH,
                        fps: targetFps,
                        showsCursor: showServerCursor,
                        captureAudio: self.config.enableAudio,
                        use10Bit: targetCodec.is10Bit
                    )
                    self.injector.updateDisplay(info.displayID)
                    _ = self.encoder.configure(
                        width: info.pixelW,
                        height: info.pixelH,
                        fps: targetFps,
                        bitrate: self.currentBitrate,
                        codec: targetCodec
                    )
                    if self.server.hasActiveClient {
                        self.server.sendServerHello(
                            width: info.pixelW, height: info.pixelH,
                            logicalWidth: info.logicalW, logicalHeight: info.logicalH,
                            fps: targetFps, codec: targetCodec.wireCodec, isVirtual: self.usingVirtualDisplay
                        )
                    }
                    if self.hasAnyActiveClient {
                        self.pushFreshKeyframe()
                    }
                } catch {
                    serverLog("[Main] capture start failed: \(error.localizedDescription)")
                }
                sem.signal()
            }
            sem.wait()
        }
    }

    private func pushFreshKeyframe() {
        encoder.requestKeyframe()
        if let pb = capturer.latestPixelBuffer() {
            encodeQueue.async { [weak self] in
                self?.encoder.encode(pixelBuffer: pb, captureTimeUs: monotonicTimeUs(), forceKeyFrame: true)
            }
        }
    }

    // MARK: - NetworkServerDelegate (Custom Low-Latency Protocol :3399)

    private func normalizeScalePercent(_ raw: UInt32) -> UInt32 {
        if raw >= 100 && raw <= 200 { return raw }
        if raw == 2 { return 200 }
        if raw == 1 { return 100 }
        return config.isHiDPIEnabled ? config.effectiveHiDPIScalePercent : 100
    }

    private func resolveCustomCodec(_ raw: UInt32) -> EncoderCodec {
        switch raw {
        case LRDP_CODEC_HEVC_10BIT.rawValue: return .hevc10
        case LRDP_CODEC_HEVC.rawValue: return .hevc
        default: return .h264
        }
    }

    func serverDidConnectClient(_ server: NetworkServer, hello: ClientHelloInfo) {
        let reqCodec = resolveCustomCodec(hello.codec)
        let reqScalePct = normalizeScalePercent(hello.scaleFactor)
        showNativeServerCursor = (hello.flags & LRDP_HELLO_FLAG_LOCAL_CURSOR) == 0
        serverLog("[Main] Native v2 ClientHello desired=\(hello.desiredWidth)x\(hello.desiredHeight)@\(hello.desiredFps)fps scale=\(reqScalePct)% codec=\(reqCodec.name) bitrate=\(hello.desiredBitrate / 1_000_000)Mbps localCursor=\(!showNativeServerCursor)")
        injector.setSwapCtrlCmd((hello.flags & LRDP_HELLO_FLAG_SWAP_CTRL_CMD) != 0 || config.swapCtrlCmd)
        if hello.desiredBitrate >= 2_000_000 { currentBitrate = min(hello.desiredBitrate, 500_000_000) }
        let targetFps = (hello.desiredFps >= 15 && hello.desiredFps <= 240) ? hello.desiredFps : currentFps
        let wantVirtual = (hello.flags & LRDP_HELLO_FLAG_USE_VIRTUAL_DISPLAY) != 0
        let w = hello.desiredWidth >= 640 ? hello.desiredWidth : config.defaultWidth
        let h = hello.desiredHeight >= 480 ? hello.desiredHeight : config.defaultHeight
        ensureDisplayAndCapture(width: w, height: h, scalePercent: reqScalePct, fps: targetFps, forceVirtual: wantVirtual || usingVirtualDisplay, codec: reqCodec)
    }

    func serverDidDisconnectClient(_ server: NetworkServer) { injector.releaseAll() }
    func serverDidRequestIDR(_ server: NetworkServer) { pushFreshKeyframe() }
    func serverDidRequestResize(_ server: NetworkServer, resize: ResizeInfo) {
        let fps = (resize.fps >= 15 && resize.fps <= 240) ? resize.fps : currentFps
        let scalePct = normalizeScalePercent(resize.scaleFactor)
        ensureDisplayAndCapture(width: resize.width, height: resize.height, scalePercent: scalePct, fps: fps, forceVirtual: true, codec: activeCodec)
    }
    func serverDidReceiveMouseMove(_ server: NetworkServer, normX: Float, normY: Float) { injector.handleMouseMove(normX: normX, normY: normY) }
    func serverDidReceiveMouseButton(_ server: NetworkServer, normX: Float, normY: Float, button: UInt8, down: Bool, clickCount: UInt32) {
        injector.handleMouseButton(normX: normX, normY: normY, button: button, down: down, explicitClickCount: clickCount)
    }
    func serverDidReceiveMouseWheel(_ server: NetworkServer, normX: Float, normY: Float, deltaX: Int32, deltaY: Int32) {
        injector.handleMouseWheel(normX: normX, normY: normY, deltaX: deltaX, deltaY: deltaY)
    }
    func serverDidReceiveKeyEvent(_ server: NetworkServer, scanCode: UInt16, vkCode: UInt16, flags: UInt32) {
        injector.handleKeyEvent(scanCode: scanCode, vkCode: vkCode, flags: flags)
    }
    func serverDidReceiveUnicodeEvent(_ server: NetworkServer, utf16Unit: UInt16, down: Bool) {
        injector.handleUnicodeEvent(utf16Unit: utf16Unit, down: down)
    }
    func serverDidSetCursorMode(_ server: NetworkServer, showServerCursor: Bool) {
        showNativeServerCursor = showServerCursor
        capturer.setShowsCursor(showServerCursor)
        serverLog("[Main] Native cursor mode -> \(showServerCursor ? "Mac server cursor" : "0ms Windows local cursor")")
    }
    func serverDidReceiveClipboardText(_ server: NetworkServer, text: String) { clipboard.applyRemoteText(text) }

    // MARK: - RDPTlsServerDelegate (C++23 Standard RDP :3389 — NLA + HEVC420/AVC420 + CLIPRDR + RDPSND)

    func rdpSessionReady(withWidth width: Int32, height: Int32, scalePercent: Int32, codec: Int32) {
        let encCodec: EncoderCodec = (codec == 2) ? .hevc : .h264
        let targetW = UInt32(max(640, width)) & ~1
        let targetH = UInt32(max(480, height)) & ~1
        let scalePct = UInt32(max(100, min(200, scalePercent)))
        expectedRdpWidth = targetW
        expectedRdpHeight = targetH
        serverLog("[Main] RDP session ready \(targetW)x\(targetH) scale=\(scalePct)% -> \(encCodec.name)")
        ensureDisplayAndCapture(width: targetW, height: targetH,
                                scalePercent: scalePct, fps: currentFps, forceVirtual: true, codec: encCodec)
    }

    func rdpResizeRequested(withWidth width: Int32, height: Int32, scalePercent: Int32) {
        let targetW = UInt32(max(640, width)) & ~1
        let targetH = UInt32(max(480, height)) & ~1
        let scalePct = UInt32(max(100, min(200, scalePercent)))
        expectedRdpWidth = targetW
        expectedRdpHeight = targetH
        ensureDisplayAndCapture(width: targetW, height: targetH,
                                scalePercent: scalePct, fps: currentFps, forceVirtual: true, codec: activeCodec)
    }

    func rdpKeyEvent(withScanCode scanCode: UInt16, extended: Bool, down: Bool) {
        let flags: UInt32 = (down ? LRDP_KEY_FLAG_DOWN : 0) | (extended ? LRDP_KEY_FLAG_EXTENDED : 0)
        injector.handleKeyEvent(scanCode: scanCode, vkCode: 0, flags: flags)
    }

    func rdpUnicodeEvent(withUtf16Unit utf16Unit: UInt16, down: Bool) {
        injector.handleUnicodeEvent(utf16Unit: utf16Unit, down: down)
    }

    func rdpMouseMove(withNormX normX: Float, normY: Float) { injector.handleMouseMove(normX: normX, normY: normY) }
    func rdpMouseButton(withNormX normX: Float, normY: Float, button: UInt8, down: Bool) {
        injector.handleMouseButton(normX: normX, normY: normY, button: button, down: down, explicitClickCount: 0)
    }
    func rdpMouseWheel(withNormX normX: Float, normY: Float, deltaX: Int32, deltaY: Int32) {
        injector.handleMouseWheel(normX: normX, normY: normY, deltaX: deltaX, deltaY: deltaY)
    }
    func rdpClipboardTextReceived(_ utf8Text: String) { clipboard.applyRemoteText(utf8Text) }
    func rdpRequestKeyframe() { encoder.requestKeyframe() }
    func rdpClientDisconnected() { injector.releaseAll() }
    func rdpLog(_ message: String) { serverLog(message) }
}

let cfg = ServerConfig.load()
let controller = LocalRDPController(config: cfg)
controller.start()
RunLoop.main.run()
