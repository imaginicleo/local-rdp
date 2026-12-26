import Foundation
import VideoToolbox
import CoreMedia
import CoreVideo

/// Hardware VideoToolbox decoder for H.265/HEVC and H.264 Annex-B streams -> zero-copy CVPixelBuffer.
final class MacVideoDecoder {
    private var session: VTDecompressionSession?
    private var formatDesc: CMVideoFormatDescription?
    private var isHevc: Bool = true
    private var vps: Data?
    private var sps: Data?
    private var pps: Data?

    var onDecodedFrame: ((CVPixelBuffer, Double) -> Void)?

    deinit { invalidate() }

    func invalidate() {
        if let s = session {
            VTDecompressionSessionInvalidate(s)
            session = nil
        }
        formatDesc = nil
        vps = nil; sps = nil; pps = nil
    }

    func decode(annexB: Data, isHevc: Bool) {
        if self.isHevc != isHevc {
            invalidate()
            self.isHevc = isHevc
        }

        let nalus = splitAnnexB(annexB)
        var sliceData = Data()
        var paramsUpdated = false

        for nalu in nalus where !nalu.isEmpty {
            if isHevc {
                let nalType = (nalu[0] >> 1) & 0x3F
                if nalType == 32 { if vps != nalu { vps = nalu; paramsUpdated = true }; continue }
                if nalType == 33 { if sps != nalu { sps = nalu; paramsUpdated = true }; continue }
                if nalType == 34 { if pps != nalu { pps = nalu; paramsUpdated = true }; continue }
                if nalType == 35 || nalType == 39 || nalType == 40 { continue } // AUD / SEI
            } else {
                let nalType = nalu[0] & 0x1F
                if nalType == 7 { if sps != nalu { sps = nalu; paramsUpdated = true }; continue }
                if nalType == 8 { if pps != nalu { pps = nalu; paramsUpdated = true }; continue }
                if nalType == 9 || nalType == 6 { continue } // AUD / SEI
            }
            var beLen = UInt32(nalu.count).bigEndian
            withUnsafeBytes(of: &beLen) { sliceData.append(contentsOf: $0) }
            sliceData.append(nalu)
        }

        if paramsUpdated || session == nil {
            if !recreateSession() { return }
        }
        guard !sliceData.isEmpty, let sess = session, let fmt = formatDesc else { return }

        var blockBuf: CMBlockBuffer?
        let count = sliceData.count
        let st1 = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault, memoryBlock: nil, blockLength: count,
            blockAllocator: kCFAllocatorDefault, customBlockSource: nil,
            offsetToData: 0, dataLength: count, flags: 0, blockBufferOut: &blockBuf
        )
        guard st1 == kCMBlockBufferNoErr, let bb = blockBuf else { return }
        sliceData.withUnsafeBytes { raw in
            if let base = raw.baseAddress {
                CMBlockBufferReplaceDataBytes(with: base, blockBuffer: bb, offsetIntoDestination: 0, dataLength: count)
            }
        }

        var sampleBuf: CMSampleBuffer?
        var sampleSize = count
        let st2 = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault, dataBuffer: bb, formatDescription: fmt,
            sampleCount: 1, sampleTimingEntryCount: 0, sampleTimingArray: nil,
            sampleSizeEntryCount: 1, sampleSizeArray: &sampleSize, sampleBufferOut: &sampleBuf
        )
        guard st2 == noErr, let sb = sampleBuf else { return }

        let t0 = Proto.nowUs()
        var outFlags = VTDecodeInfoFlags()
        VTDecompressionSessionDecodeFrame(sess, sampleBuffer: sb, flags: [], infoFlagsOut: &outFlags) { [weak self] status, _, imageBuffer, _, _ in
            guard status == noErr, let pb = imageBuffer else { return }
            let decMs = Double(Proto.nowUs() - t0) / 1000.0
            self?.onDecodedFrame?(pb, decMs)
        }
    }

    private func recreateSession() -> Bool {
        var newDesc: CMVideoFormatDescription?
        let status: OSStatus
        if isHevc {
            guard let v = vps, let s = sps, let p = pps else { return false }
            status = v.withUnsafeBytes { vp in
                s.withUnsafeBytes { sp in
                    p.withUnsafeBytes { pp in
                        let ptrs: [UnsafePointer<UInt8>] = [
                            vp.bindMemory(to: UInt8.self).baseAddress!,
                            sp.bindMemory(to: UInt8.self).baseAddress!,
                            pp.bindMemory(to: UInt8.self).baseAddress!
                        ]
                        let sizes = [v.count, s.count, p.count]
                        return CMVideoFormatDescriptionCreateFromHEVCParameterSets(
                            allocator: kCFAllocatorDefault, parameterSetCount: 3,
                            parameterSetPointers: ptrs, parameterSetSizes: sizes,
                            nalUnitHeaderLength: 4, extensions: nil, formatDescriptionOut: &newDesc
                        )
                    }
                }
            }
        } else {
            guard let s = sps, let p = pps else { return false }
            status = s.withUnsafeBytes { sp in
                p.withUnsafeBytes { pp in
                    let ptrs: [UnsafePointer<UInt8>] = [
                        sp.bindMemory(to: UInt8.self).baseAddress!,
                        pp.bindMemory(to: UInt8.self).baseAddress!
                    ]
                    let sizes = [s.count, p.count]
                    return CMVideoFormatDescriptionCreateFromH264ParameterSets(
                        allocator: kCFAllocatorDefault, parameterSetCount: 2,
                        parameterSetPointers: ptrs, parameterSetSizes: sizes,
                        nalUnitHeaderLength: 4, formatDescriptionOut: &newDesc
                    )
                }
            }
        }
        guard status == noErr, let desc = newDesc else { return false }

        if let old = session {
            VTDecompressionSessionInvalidate(old)
            session = nil
        }

        let attrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            kCVPixelBufferMetalCompatibilityKey: kCFBooleanTrue!
        ]
        var newSess: VTDecompressionSession?
        let st = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault, formatDescription: desc,
            decoderSpecification: [kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: kCFBooleanTrue!] as CFDictionary,
            imageBufferAttributes: attrs as CFDictionary,
            outputCallback: nil, decompressionSessionOut: &newSess
        )
        guard st == noErr, let sess = newSess else { return false }
        VTSessionSetProperty(sess, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        formatDesc = desc
        session = sess
        return true
    }

    private func splitAnnexB(_ data: Data) -> [Data] {
        var result: [Data] = []
        let bytes = [UInt8](data)
        let n = bytes.count
        var i = 0
        var naluStart = -1

        while i < n {
            if i + 3 < n && bytes[i] == 0 && bytes[i+1] == 0 && bytes[i+2] == 0 && bytes[i+3] == 1 {
                if naluStart >= 0 && i > naluStart { result.append(Data(bytes[naluStart..<i])) }
                naluStart = i + 4; i += 4
            } else if i + 2 < n && bytes[i] == 0 && bytes[i+1] == 0 && bytes[i+2] == 1 {
                if naluStart >= 0 && i > naluStart { result.append(Data(bytes[naluStart..<i])) }
                naluStart = i + 3; i += 3
            } else {
                i += 1
            }
        }
        if naluStart >= 0 && n > naluStart { result.append(Data(bytes[naluStart..<n])) }
        return result
    }
}
