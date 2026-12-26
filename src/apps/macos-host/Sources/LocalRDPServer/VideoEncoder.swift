import Foundation
import VideoToolbox
import CoreMedia
import CoreVideo
import ObjCBridge

enum EncoderCodec: Int32 {
    case h264 = 1
    case hevc = 2
    case hevc10 = 3

    var name: String {
        switch self {
        case .h264: return "H.264/AVC"
        case .hevc: return "H.265/HEVC"
        case .hevc10: return "H.265/HEVC 10-bit"
        }
    }
    var cmCodecType: CMVideoCodecType { self == .h264 ? kCMVideoCodecType_H264 : kCMVideoCodecType_HEVC }
    var isHevc: Bool { self == .hevc || self == .hevc10 }
    var is10Bit: Bool { self == .hevc10 }
    var wireCodec: LrdpCodec {
        switch self {
        case .h264: return LRDP_CODEC_H264
        case .hevc: return LRDP_CODEC_HEVC
        case .hevc10: return LRDP_CODEC_HEVC_10BIT
        }
    }
}

struct EncodedFrame {
    let annexB: Data
    let captureTimeUs: UInt64
    let encodeTimeUs: UInt64
    let width: UInt32
    let height: UInt32
    let isKeyFrame: Bool
    let codec: EncoderCodec
}

final class VideoEncoder {
    private let lock = NSLock()
    private var session: VTCompressionSession?
    private var width: Int32 = 0
    private var height: Int32 = 0
    private var fps: Int32 = 60
    private var bitrate: Int32 = 40_000_000
    private var activeCodec: EncoderCodec = .h264
    private var forceNextKeyframe: Bool = true
    private var inFlightCount: Int = 0
    private let maxInFlightEncodes: Int = 2
    private let onFrame: (EncodedFrame) -> Void

    init(onFrame: @escaping (EncodedFrame) -> Void) {
        self.onFrame = onFrame
    }

    deinit {
        invalidate()
    }

    var codec: EncoderCodec {
        lock.lock(); defer { lock.unlock() }
        return activeCodec
    }

    func configure(width: UInt32, height: UInt32, fps: UInt32, bitrate: UInt32, codec: EncoderCodec = .h264) -> Bool {
        let w = Int32(width & ~1)
        let h = Int32(height & ~1)
        let f = Int32(max(15, min(240, fps)))
        let b = Int32(max(2_000_000, min(500_000_000, bitrate)))

        lock.lock()
        if session != nil && w == self.width && h == self.height && f == self.fps && b == self.bitrate && codec == self.activeCodec {
            lock.unlock()
            return true
        }
        let existing = session
        session = nil
        self.width = w
        self.height = h
        self.fps = f
        self.bitrate = b
        self.activeCodec = codec
        self.forceNextKeyframe = true
        lock.unlock()

        // MUST invalidate outside self.lock so vtencoder-callback-queue cannot AB-BA deadlock on self.lock!
        if let old = existing {
            VTCompressionSessionInvalidate(old)
        }
        lock.lock()
        inFlightCount = 0
        lock.unlock()

        // ALWAYS prefer EnableLowLatencyRateControl=true: without it, Apple M4 VideoToolbox adds ~100ms lookahead delay!
        if let s = createSession(width: w, height: h, fps: f, bitrate: b, codec: codec, lowLatencySpec: true) {
            lock.lock(); session = s; lock.unlock()
            serverLog("[VideoEncoder] initialized \(codec.name) \(w)x\(h) @ \(f)fps \(b / 1_000_000)Mbps (low-latency)")
            return true
        }
        serverLog("[VideoEncoder] low-latency spec failed for \(codec.name), retrying standard real-time...")
        if let s = createSession(width: w, height: h, fps: f, bitrate: b, codec: codec, lowLatencySpec: false) {
            lock.lock(); session = s; lock.unlock()
            serverLog("[VideoEncoder] initialized \(codec.name) \(w)x\(h) @ \(f)fps \(b / 1_000_000)Mbps (real-time)")
            return true
        }
        serverLog("[VideoEncoder] ERROR: failed to initialize VTCompressionSession for \(codec.name)")
        return false
    }

    private func createSession(width: Int32, height: Int32, fps: Int32, bitrate: Int32, codec: EncoderCodec, lowLatencySpec: Bool) -> VTCompressionSession? {
        var spec: [CFString: Any] = [
            kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: kCFBooleanTrue!
        ]
        if lowLatencySpec {
            spec[kVTVideoEncoderSpecification_EnableLowLatencyRateControl] = kCFBooleanTrue
        }

        let callback: VTCompressionOutputCallback = { refcon, _, status, _, sampleBuffer in
            guard let refcon = refcon else { return }
            let encoder = Unmanaged<VideoEncoder>.fromOpaque(refcon).takeUnretainedValue()
            encoder.decrementInFlight()
            guard status == noErr, let sampleBuffer = sampleBuffer else { return }
            encoder.handleEncodedSample(sampleBuffer)
        }

        var newSession: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            width: width,
            height: height,
            codecType: codec.cmCodecType,
            encoderSpecification: spec.isEmpty ? nil : (spec as CFDictionary),
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: callback,
            refcon: Unmanaged.passUnretained(self).toOpaque(),
            compressionSessionOut: &newSession
        )
        guard status == noErr, let s = newSession else {
            serverLog("[VideoEncoder] VTCompressionSessionCreate(\(codec.name)) failed status=\(status)")
            return nil
        }

        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_AllowFrameReordering, value: kCFBooleanFalse)
        if codec == .hevc10 {
            VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ProfileLevel, value: kVTProfileLevel_HEVC_Main10_AutoLevel)
        } else if codec == .hevc {
            VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ProfileLevel, value: kVTProfileLevel_HEVC_Main_AutoLevel)
        } else {
            VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ProfileLevel, value: kVTProfileLevel_H264_High_AutoLevel)
            VTSessionSetProperty(s, key: kVTCompressionPropertyKey_H264EntropyMode, value: kVTH264EntropyMode_CABAC)
        }
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_AverageBitRate, value: NSNumber(value: bitrate))
        if !lowLatencySpec {
            VTSessionSetProperty(s, key: kVTCompressionPropertyKey_Quality, value: NSNumber(value: 0.92))
        }
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: NSNumber(value: fps))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_MaxKeyFrameInterval, value: NSNumber(value: fps * 2))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, value: NSNumber(value: 2.0))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ColorPrimaries, value: kCVImageBufferColorPrimaries_ITU_R_709_2)
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_TransferFunction, value: kCVImageBufferTransferFunction_ITU_R_709_2)
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_YCbCrMatrix, value: kCVImageBufferYCbCrMatrix_ITU_R_709_2)

        let bytesPerSec = Double(bitrate) / 8.0 * 1.5
        let limits: [NSNumber] = [NSNumber(value: bytesPerSec), NSNumber(value: 1.0)]
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_DataRateLimits, value: limits as CFArray)

        let prepStatus = VTCompressionSessionPrepareToEncodeFrames(s)
        if prepStatus != noErr {
            VTCompressionSessionInvalidate(s)
            return nil
        }
        return s
    }

    func requestKeyframe() {
        lock.lock()
        forceNextKeyframe = true
        lock.unlock()
    }

    private func decrementInFlight() {
        lock.lock()
        if inFlightCount > 0 { inFlightCount -= 1 }
        lock.unlock()
    }

    func encode(pixelBuffer: CVPixelBuffer, captureTimeUs: UInt64, forceKeyFrame: Bool = false) {
        lock.lock()
        guard let s = session else { lock.unlock(); return }
        if !forceKeyFrame && inFlightCount >= maxInFlightEncodes {
            lock.unlock()
            return // Prevent VideoToolbox internal queue from backing up to 5-6 frames (~105ms latency!)
        }
        inFlightCount += 1
        let shouldForce = forceKeyFrame || forceNextKeyframe
        if shouldForce { forceNextKeyframe = false }
        let curFps = fps
        lock.unlock()

        let pts = CMTime(value: Int64(captureTimeUs), timescale: 1_000_000)
        let duration = CMTime(value: 1, timescale: max(1, curFps))
        var frameProps: CFDictionary? = nil
        if shouldForce {
            frameProps = [kVTEncodeFrameOptionKey_ForceKeyFrame: kCFBooleanTrue] as CFDictionary
        }
        var infoFlags = VTEncodeInfoFlags()
        let st = VTCompressionSessionEncodeFrame(s, imageBuffer: pixelBuffer, presentationTimeStamp: pts,
                                                 duration: duration, frameProperties: frameProps,
                                                 sourceFrameRefcon: nil, infoFlagsOut: &infoFlags)
        if st != noErr {
            decrementInFlight()
        }
    }

    func invalidate() {
        lock.lock()
        let old = session
        session = nil
        lock.unlock()
        if let s = old {
            VTCompressionSessionInvalidate(s)
        }
    }

    private func handleEncodedSample(_ sampleBuffer: CMSampleBuffer) {
        guard CMSampleBufferDataIsReady(sampleBuffer) else { return }
        let nowUs = monotonicTimeUs()
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let captureUs = pts.isValid ? UInt64(max(0, pts.value)) : nowUs
        let encodeUs = nowUs >= captureUs ? (nowUs - captureUs) : 0

        var isKeyFrame = true
        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[CFString: Any]],
           let first = attachments.first,
           let notSync = first[kCMSampleAttachmentKey_NotSync] as? Bool {
            isKeyFrame = !notSync
        }

        guard let formatDesc = CMSampleBufferGetFormatDescription(sampleBuffer),
              let blockBuffer = CMSampleBufferGetDataBuffer(sampleBuffer) else { return }

        let subType = CMFormatDescriptionGetMediaSubType(formatDesc)
        let curCodec = self.codec
        let frameCodec: EncoderCodec = (subType == kCMVideoCodecType_HEVC) ? (curCodec == .hevc10 ? .hevc10 : .hevc) : .h264
        let dims = CMVideoFormatDescriptionGetDimensions(formatDesc)
        let startCode: [UInt8] = [0x00, 0x00, 0x00, 0x01]

        var naluHeaderLen: Int32 = 4
        var paramCount: Int = 0
        if frameCodec.isHevc {
            CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                formatDesc, parameterSetIndex: 0, parameterSetPointerOut: nil,
                parameterSetSizeOut: nil, parameterSetCountOut: &paramCount,
                nalUnitHeaderLengthOut: &naluHeaderLen)
        } else {
            CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                formatDesc, parameterSetIndex: 0, parameterSetPointerOut: nil,
                parameterSetSizeOut: nil, parameterSetCountOut: &paramCount,
                nalUnitHeaderLengthOut: &naluHeaderLen)
        }

        let totalLength = CMBlockBufferGetDataLength(blockBuffer)
        var annexB = Data(capacity: totalLength + 192)

        if isKeyFrame {
            for i in 0..<paramCount {
                var ptr: UnsafePointer<UInt8>?
                var size: Int = 0
                let st: OSStatus
                if frameCodec.isHevc {
                    st = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                        formatDesc, parameterSetIndex: i, parameterSetPointerOut: &ptr,
                        parameterSetSizeOut: &size, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil)
                } else {
                    st = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                        formatDesc, parameterSetIndex: i, parameterSetPointerOut: &ptr,
                        parameterSetSizeOut: &size, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil)
                }
                if st == noErr, let p = ptr, size > 0 {
                    annexB.append(contentsOf: startCode)
                    annexB.append(p, count: size)
                }
            }
        }

        var rawBuf = Data(count: totalLength)
        let copySt = rawBuf.withUnsafeMutableBytes { dst -> OSStatus in
            guard let base = dst.baseAddress else { return -1 }
            return CMBlockBufferCopyDataBytes(blockBuffer, atOffset: 0, dataLength: totalLength, destination: base)
        }
        guard copySt == kCMBlockBufferNoErr else { return }

        let hdrLen = Int(max(1, min(4, naluHeaderLen)))
        var offset = 0
        rawBuf.withUnsafeBytes { raw in
            guard let base = raw.bindMemory(to: UInt8.self).baseAddress else { return }
            while offset + hdrLen <= totalLength {
                var naluLen = 0
                for j in 0..<hdrLen { naluLen = (naluLen << 8) | Int(base[offset + j]) }
                offset += hdrLen
                guard naluLen > 0 && offset + naluLen <= totalLength else { break }
                annexB.append(contentsOf: startCode)
                annexB.append(base + offset, count: naluLen)
                offset += naluLen
            }
        }

        guard !annexB.isEmpty else { return }
        onFrame(EncodedFrame(
            annexB: annexB,
            captureTimeUs: captureUs,
            encodeTimeUs: encodeUs,
            width: UInt32(max(0, dims.width)),
            height: UInt32(max(0, dims.height)),
            isKeyFrame: isKeyFrame,
            codec: frameCodec
        ))
    }
}
