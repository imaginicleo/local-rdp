import Foundation
import Darwin
import ObjCBridge

@inline(__always)
func monotonicTimeUs() -> UInt64 {
    var ts = timespec()
    clock_gettime(CLOCK_UPTIME_RAW, &ts)
    return UInt64(ts.tv_sec) * 1_000_000 + UInt64(ts.tv_nsec) / 1_000
}

enum Wire {
    static let headerSize = 20

    static func appendU16LE(_ data: inout Data, _ v: UInt16) {
        var le = v.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    static func appendU32LE(_ data: inout Data, _ v: UInt32) {
        var le = v.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    static func appendI32LE(_ data: inout Data, _ v: Int32) {
        var le = v.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    static func appendU64LE(_ data: inout Data, _ v: UInt64) {
        var le = v.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    static func readU16LE(_ data: Data, at offset: Int) -> UInt16 {
        let b0 = UInt16(data[data.startIndex + offset])
        let b1 = UInt16(data[data.startIndex + offset + 1])
        return b0 | (b1 << 8)
    }

    static func readU32LE(_ data: Data, at offset: Int) -> UInt32 {
        let b0 = UInt32(data[data.startIndex + offset])
        let b1 = UInt32(data[data.startIndex + offset + 1])
        let b2 = UInt32(data[data.startIndex + offset + 2])
        let b3 = UInt32(data[data.startIndex + offset + 3])
        return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24)
    }

    static func readI32LE(_ data: Data, at offset: Int) -> Int32 {
        return Int32(bitPattern: readU32LE(data, at: offset))
    }

    static func readU64LE(_ data: Data, at offset: Int) -> UInt64 {
        let lo = UInt64(readU32LE(data, at: offset))
        let hi = UInt64(readU32LE(data, at: offset + 4))
        return lo | (hi << 32)
    }

    static func readFloatLE(_ data: Data, at offset: Int) -> Float {
        return Float(bitPattern: readU32LE(data, at: offset))
    }

    static func makePacket(type: LrdpMsgType, flags: UInt32 = 0, seq: UInt32, payload: Data) -> Data {
        var out = Data(capacity: headerSize + payload.count)
        appendU32LE(&out, LRDP_MAGIC)
        appendU16LE(&out, UInt16(LRDP_PROTO_VERSION))
        appendU16LE(&out, UInt16(type.rawValue))
        appendU32LE(&out, flags)
        appendU32LE(&out, UInt32(payload.count))
        appendU32LE(&out, seq)
        out.append(payload)
        return out
    }

    static func makeServerHelloPayload(
        width: UInt32,
        height: UInt32,
        logicalWidth: UInt32,
        logicalHeight: UInt32,
        fps: UInt32,
        codec: LrdpCodec,
        isVirtual: Bool
    ) -> Data {
        var d = Data(capacity: 28)
        appendU32LE(&d, width)
        appendU32LE(&d, height)
        appendU32LE(&d, logicalWidth)
        appendU32LE(&d, logicalHeight)
        appendU32LE(&d, fps)
        appendU32LE(&d, codec.rawValue)
        appendU32LE(&d, isVirtual ? 1 : 0)
        return d
    }

    static func makeVideoFramePacket(
        seq: UInt32,
        captureTimeUs: UInt64,
        encodeTimeUs: UInt64,
        width: UInt32,
        height: UInt32,
        frameIndex: UInt32,
        frameFlags: UInt32,
        annexBData: Data
    ) -> Data {
        let payloadLen = 32 + annexBData.count
        var out = Data(capacity: headerSize + payloadLen)
        appendU32LE(&out, LRDP_MAGIC)
        appendU16LE(&out, UInt16(LRDP_PROTO_VERSION))
        appendU16LE(&out, UInt16(LRDP_MSG_VIDEO_FRAME.rawValue))
        appendU32LE(&out, frameFlags)
        appendU32LE(&out, UInt32(payloadLen))
        appendU32LE(&out, seq)
        // LrdpVideoFrameMeta (32 bytes)
        appendU64LE(&out, captureTimeUs)
        appendU64LE(&out, encodeTimeUs)
        appendU32LE(&out, width)
        appendU32LE(&out, height)
        appendU32LE(&out, frameIndex)
        appendU32LE(&out, frameFlags)
        out.append(annexBData)
        return out
    }
}

struct ParsedHeader {
    let version: UInt16
    let type: UInt16
    let flags: UInt32
    let payloadSize: UInt32
    let seq: UInt32

    static func parse(_ data: Data) -> ParsedHeader? {
        guard data.count >= Wire.headerSize else { return nil }
        let magic = Wire.readU32LE(data, at: 0)
        guard magic == LRDP_MAGIC else { return nil }
        let version = Wire.readU16LE(data, at: 4)
        let type = Wire.readU16LE(data, at: 6)
        let flags = Wire.readU32LE(data, at: 8)
        let payloadSize = Wire.readU32LE(data, at: 12)
        let seq = Wire.readU32LE(data, at: 16)
        guard payloadSize <= LRDP_MAX_PAYLOAD else { return nil }
        return ParsedHeader(version: version, type: type, flags: flags, payloadSize: payloadSize, seq: seq)
    }
}

func serverLog(_ msg: String) {
    let ts = String(format: "%.3f", Double(monotonicTimeUs()) / 1_000_000.0)
    let line = "[\(ts)] \(msg)\n"
    if let data = line.data(using: .utf8) {
        FileHandle.standardOutput.write(data)
    }
}
