import Foundation
import ScreenCaptureKit
import CoreMedia
import CoreVideo
import CoreGraphics

final class ScreenCapturer: NSObject, SCStreamOutput, SCStreamDelegate {
    private let sampleQueue = DispatchQueue(label: "com.localrdp.capture.video", qos: .userInteractive)
    private let audioQueue = DispatchQueue(label: "com.localrdp.capture.audio", qos: .userInteractive)
    private let lock = NSLock()
    private var stream: SCStream?
    private var lastConfig: SCStreamConfiguration?
    private var lastPixelBuffer: CVPixelBuffer?
    private var currentDisplayID: CGDirectDisplayID = kCGNullDirectDisplay
    private var currentPixelWidth: UInt32 = 0
    private var currentPixelHeight: UInt32 = 0
    private var currentLogicalWidth: UInt32 = 0
    private var currentLogicalHeight: UInt32 = 0

    private let onFrame: (CVPixelBuffer, UInt64) -> Void
    private let onAudioPcm: (Data) -> Void
    private let onStreamError: (Error) -> Void

    init(onFrame: @escaping (CVPixelBuffer, UInt64) -> Void,
         onAudioPcm: @escaping (Data) -> Void,
         onStreamError: @escaping (Error) -> Void) {
        self.onFrame = onFrame
        self.onAudioPcm = onAudioPcm
        self.onStreamError = onStreamError
        super.init()
    }

    var activeDisplayID: CGDirectDisplayID {
        lock.withLock { currentDisplayID }
    }

    var activeDimensions: (pixelW: UInt32, pixelH: UInt32, logicalW: UInt32, logicalH: UInt32) {
        lock.withLock { (currentPixelWidth, currentPixelHeight, currentLogicalWidth, currentLogicalHeight) }
    }

    func latestPixelBuffer() -> CVPixelBuffer? {
        lock.withLock { lastPixelBuffer }
    }

    func start(preferredDisplayID: CGDirectDisplayID?,
               pixelWidth: UInt32?,
               pixelHeight: UInt32?,
               fps: UInt32,
               showsCursor: Bool = true,
               captureAudio: Bool = true,
               use10Bit: Bool = false) async throws -> (displayID: CGDirectDisplayID, pixelW: UInt32, pixelH: UInt32, logicalW: UInt32, logicalH: UInt32) {
        await stop()

        var targetDisplay: SCDisplay?
        for attempt in 0..<15 {
            let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
            if let wanted = preferredDisplayID, wanted != kCGNullDirectDisplay {
                if let match = content.displays.first(where: { $0.displayID == wanted }) {
                    targetDisplay = match
                    break
                }
                if attempt < 14 {
                    try await Task.sleep(nanoseconds: 200_000_000)
                    continue
                }
            }
            if let first = content.displays.first {
                targetDisplay = first
                break
            }
            if attempt < 14 { try await Task.sleep(nanoseconds: 200_000_000) }
        }

        guard let display = targetDisplay else {
            throw NSError(domain: "LocalRDP", code: -1, userInfo: [NSLocalizedDescriptionKey: "No captureable display found"])
        }

        let bounds = CGDisplayBounds(display.displayID)
        let logW = UInt32(max(1, Int(bounds.width)))
        let logH = UInt32(max(1, Int(bounds.height)))

        let mode = CGDisplayCopyDisplayMode(display.displayID)
        let nativeW = UInt32(mode?.pixelWidth ?? Int(logW))
        let nativeH = UInt32(mode?.pixelHeight ?? Int(logH))

        let capW = (pixelWidth ?? nativeW) & ~1
        let capH = (pixelHeight ?? nativeH) & ~1

        let filter = SCContentFilter(display: display, excludingWindows: [])
        let cfg = SCStreamConfiguration()
        cfg.width = Int(max(64, capW))
        cfg.height = Int(max(64, capH))
        cfg.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(max(15, min(240, fps))))
        cfg.pixelFormat = use10Bit ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        cfg.showsCursor = showsCursor
        cfg.queueDepth = 4
        if captureAudio {
            cfg.capturesAudio = true
            cfg.excludesCurrentProcessAudio = true
            cfg.sampleRate = 48000
            cfg.channelCount = 2
        }

        let newStream = SCStream(filter: filter, configuration: cfg, delegate: self)
        try newStream.addStreamOutput(self, type: .screen, sampleHandlerQueue: sampleQueue)
        if captureAudio {
            try? newStream.addStreamOutput(self, type: .audio, sampleHandlerQueue: audioQueue)
        }
        try await newStream.startCapture()

        lock.withLock {
            self.stream = newStream
            self.lastConfig = cfg
            self.currentDisplayID = display.displayID
            self.currentPixelWidth = UInt32(cfg.width)
            self.currentPixelHeight = UInt32(cfg.height)
            self.currentLogicalWidth = logW
            self.currentLogicalHeight = logH
            self.lastPixelBuffer = nil
        }

        serverLog("[ScreenCapturer] started displayID=\(display.displayID) bounds=(\(bounds.origin.x),\(bounds.origin.y),\(bounds.size.width)x\(bounds.size.height)) pixel=\(cfg.width)x\(cfg.height) logical=\(logW)x\(logH) @ \(fps)fps 10bit=\(use10Bit) audio=\(captureAudio)")
        return (display.displayID, UInt32(cfg.width), UInt32(cfg.height), logW, logH)
    }

    func setShowsCursor(_ show: Bool) {
        let pair: (SCStream, SCStreamConfiguration)? = lock.withLock {
            guard let s = stream, let cfg = lastConfig else { return nil }
            cfg.showsCursor = show
            return (s, cfg)
        }
        if let (s, cfg) = pair {
            Task {
                try? await s.updateConfiguration(cfg)
            }
        }
    }

    func stop() async {
        let old: SCStream? = lock.withLock {
            let s = stream
            stream = nil
            lastConfig = nil
            return s
        }
        if let s = old {
            do { try await s.stopCapture() } catch {}
        }
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sampleBuffer: CMSampleBuffer, of type: SCStreamOutputType) {
        guard CMSampleBufferIsValid(sampleBuffer) else { return }
        if type == .audio {
            handleAudioSample(sampleBuffer)
            return
        }
        guard type == .screen else { return }

        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]],
           let first = attachments.first,
           let statusRaw = first[.status] as? Int,
           let status = SCFrameStatus(rawValue: statusRaw),
           status != .complete {
            return
        }

        guard let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        let nowUs = monotonicTimeUs()
        lock.withLock { lastPixelBuffer = pixelBuffer }
        onFrame(pixelBuffer, nowUs)
    }

    private func handleAudioSample(_ sampleBuffer: CMSampleBuffer) {
        guard let fmt = CMSampleBufferGetFormatDescription(sampleBuffer),
              let asbdPtr = CMAudioFormatDescriptionGetStreamBasicDescription(fmt) else { return }
        let asbd = asbdPtr.pointee
        let numSamples = CMSampleBufferGetNumSamples(sampleBuffer)
        guard numSamples > 0, asbd.mChannelsPerFrame >= 1 else { return }

        var blockBuf: CMBlockBuffer?
        var listSize = MemoryLayout<AudioBufferList>.size + MemoryLayout<AudioBuffer>.size
        let rawList = UnsafeMutableRawPointer.allocate(byteCount: listSize, alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { rawList.deallocate() }
        let ablPtr = rawList.bindMemory(to: AudioBufferList.self, capacity: 1)

        let st = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer, bufferListSizeNeededOut: &listSize,
            bufferListOut: ablPtr, bufferListSize: listSize,
            blockBufferAllocator: nil, blockBufferMemoryAllocator: nil,
            flags: kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment,
            blockBufferOut: &blockBuf
        )
        guard st == noErr else { return }

        let buffers = UnsafeMutableAudioBufferListPointer(ablPtr)
        let isFloat = (asbd.mFormatFlags & kAudioFormatFlagIsFloat) != 0
        let isNonInterleaved = (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0

        var pcm = Data(count: numSamples * 4) // 48kHz stereo 16-bit interleaved
        pcm.withUnsafeMutableBytes { outRaw in
            guard let dst = outRaw.bindMemory(to: Int16.self).baseAddress else { return }
            if isFloat && isNonInterleaved && buffers.count >= 2,
               let lPtr = buffers[0].mData?.assumingMemoryBound(to: Float.self),
               let rPtr = buffers[1].mData?.assumingMemoryBound(to: Float.self) {
                for i in 0..<numSamples {
                    let l = max(-1.0, min(1.0, lPtr[i]))
                    let r = max(-1.0, min(1.0, rPtr[i]))
                    dst[i * 2]     = Int16(l * 32767.0)
                    dst[i * 2 + 1] = Int16(r * 32767.0)
                }
            } else if isFloat && !isNonInterleaved, let p = buffers[0].mData?.assumingMemoryBound(to: Float.self) {
                let ch = Int(asbd.mChannelsPerFrame)
                for i in 0..<numSamples {
                    let l = max(-1.0, min(1.0, p[i * ch]))
                    let r = ch > 1 ? max(-1.0, min(1.0, p[i * ch + 1])) : l
                    dst[i * 2]     = Int16(l * 32767.0)
                    dst[i * 2 + 1] = Int16(r * 32767.0)
                }
            }
        }
        onAudioPcm(pcm)
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        let isCurrent = lock.withLock { self.stream === stream }
        guard isCurrent else { return }
        serverLog("[ScreenCapturer] stream stopped with error: \(error.localizedDescription)")
        onStreamError(error)
    }
}
