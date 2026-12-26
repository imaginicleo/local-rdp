import Foundation
import Darwin
import ObjCBridge

struct ClientHelloInfo {
    let desiredWidth: UInt32
    let desiredHeight: UInt32
    let desiredFps: UInt32
    let desiredBitrate: UInt32
    let codec: UInt32
    let scaleFactor: UInt32
    let flags: UInt32
}

struct ResizeInfo {
    let width: UInt32
    let height: UInt32
    let scaleFactor: UInt32
    let fps: UInt32
}

protocol NetworkServerDelegate: AnyObject {
    func serverDidConnectClient(_ server: NetworkServer, hello: ClientHelloInfo)
    func serverDidDisconnectClient(_ server: NetworkServer)
    func serverDidRequestIDR(_ server: NetworkServer)
    func serverDidRequestResize(_ server: NetworkServer, resize: ResizeInfo)
    func serverDidReceiveMouseMove(_ server: NetworkServer, normX: Float, normY: Float)
    func serverDidReceiveMouseButton(_ server: NetworkServer, normX: Float, normY: Float, button: UInt8, down: Bool, clickCount: UInt32)
    func serverDidReceiveMouseWheel(_ server: NetworkServer, normX: Float, normY: Float, deltaX: Int32, deltaY: Int32)
    func serverDidReceiveKeyEvent(_ server: NetworkServer, scanCode: UInt16, vkCode: UInt16, flags: UInt32)
    func serverDidReceiveUnicodeEvent(_ server: NetworkServer, utf16Unit: UInt16, down: Bool)
    func serverDidSetCursorMode(_ server: NetworkServer, showServerCursor: Bool)
    func serverDidReceiveClipboardText(_ server: NetworkServer, text: String)
}

final class NetworkServer {
    weak var delegate: NetworkServerDelegate?

    private let port: UInt16
    private var listenFd: Int32 = -1
    private let stateLock = NSLock()
    private var clientFd: Int32 = -1
    private var clientGeneration: UInt64 = 0
    private var sendSeq: UInt32 = 0
    private var frameIndex: UInt32 = 0

    // Bounded outgoing frame queue for low-latency backpressure
    private let sendQueue = DispatchQueue(label: "com.localrdp.netsend", qos: .userInteractive)
    private let backlogLock = NSLock()
    private var pendingFrames: Int = 0
    private var needKeyframeRecovery: Bool = false
    private let maxPendingFrames = 6
    private var clientAudioEnabled: Bool = true

    init(port: UInt16) {
        self.port = port
    }

    var hasActiveClient: Bool {
        stateLock.lock(); defer { stateLock.unlock() }
        return clientFd >= 0
    }

    func start() -> Bool {
        signal(SIGPIPE, SIG_IGN)
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else {
            serverLog("[NetworkServer] socket() failed errno=\(errno)")
            return false
        }

        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        addr.sin_addr = in_addr(s_addr: INADDR_ANY.bigEndian)

        let bindRes = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard bindRes == 0 else {
            serverLog("[NetworkServer] bind(:\(port)) failed errno=\(errno)")
            Darwin.close(fd)
            return false
        }

        guard Darwin.listen(fd, 8) == 0 else {
            serverLog("[NetworkServer] listen() failed errno=\(errno)")
            Darwin.close(fd)
            return false
        }

        listenFd = fd
        serverLog("[NetworkServer] listening on 0.0.0.0:\(port)")

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            self?.acceptLoop()
        }
        return true
    }

    private func acceptLoop() {
        while listenFd >= 0 {
            var clientAddr = sockaddr_in()
            var len = socklen_t(MemoryLayout<sockaddr_in>.size)
            let cfd = withUnsafeMutablePointer(to: &clientAddr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    Darwin.accept(listenFd, $0, &len)
                }
            }
            if cfd < 0 {
                if errno == EINTR { continue }
                break
            }

            var yes: Int32 = 1
            setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &yes, socklen_t(MemoryLayout<Int32>.size))
            setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))
            var bufSize: Int32 = 8 * 1024 * 1024
            setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &bufSize, socklen_t(MemoryLayout<Int32>.size))
            setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &bufSize, socklen_t(MemoryLayout<Int32>.size))

            var ipBuf = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
            var sinAddr = clientAddr.sin_addr
            inet_ntop(AF_INET, &sinAddr, &ipBuf, socklen_t(INET_ADDRSTRLEN))
            let ipStr = String(cString: ipBuf)
            serverLog("[NetworkServer] client connected from \(ipStr):\(UInt16(bigEndian: clientAddr.sin_port))")

            stateLock.lock()
            let prevFd = clientFd
            clientGeneration &+= 1
            let myGen = clientGeneration
            clientFd = cfd
            sendSeq = 0
            frameIndex = 0
            stateLock.unlock()

            backlogLock.lock()
            pendingFrames = 0
            needKeyframeRecovery = false
            backlogLock.unlock()

            if prevFd >= 0 {
                Darwin.shutdown(prevFd, SHUT_RDWR)
                Darwin.close(prevFd)
            }

            DispatchQueue.global(qos: .userInteractive).async { [weak self] in
                self?.clientReadLoop(fd: cfd, generation: myGen)
            }
        }
    }

    private func readExact(fd: Int32, count: Int) -> Data? {
        if count == 0 { return Data() }
        var data = Data(count: count)
        var received = 0
        let ok = data.withUnsafeMutableBytes { raw -> Bool in
            guard let base = raw.baseAddress else { return false }
            while received < count {
                let n = Darwin.recv(fd, base.advanced(by: received), count - received, 0)
                if n > 0 {
                    received += n
                } else if n == 0 {
                    return false
                } else {
                    if errno == EINTR { continue }
                    return false
                }
            }
            return true
        }
        return ok ? data : nil
    }

    private func writeAll(fd: Int32, data: Data) -> Bool {
        let total = data.count
        var sent = 0
        return data.withUnsafeBytes { raw -> Bool in
            guard let base = raw.baseAddress else { return false }
            while sent < total {
                let n = Darwin.send(fd, base.advanced(by: sent), total - sent, 0)
                if n > 0 {
                    sent += n
                } else if n < 0 && errno == EINTR {
                    continue
                } else {
                    return false
                }
            }
            return true
        }
    }

    private func clientReadLoop(fd: Int32, generation: UInt64) {
        defer {
            var wasActive = false
            stateLock.lock()
            if clientGeneration == generation && clientFd == fd {
                clientFd = -1
                wasActive = true
            }
            stateLock.unlock()
            Darwin.shutdown(fd, SHUT_RDWR)
            Darwin.close(fd)
            if wasActive {
                serverLog("[NetworkServer] client disconnected")
                delegate?.serverDidDisconnectClient(self)
            }
        }

        while true {
            guard let hdrData = readExact(fd: fd, count: Wire.headerSize),
                  let hdr = ParsedHeader.parse(hdrData) else {
                break
            }
            guard let payload = readExact(fd: fd, count: Int(hdr.payloadSize)) else {
                break
            }
            handleMessage(header: hdr, payload: payload, fd: fd, generation: generation)
        }
    }

    private func handleMessage(header: ParsedHeader, payload: Data, fd: Int32, generation: UInt64) {
        switch UInt32(header.type) {
        case LRDP_MSG_CLIENT_HELLO.rawValue:
            guard payload.count >= 24 else { return }
            let info = ClientHelloInfo(
                desiredWidth: Wire.readU32LE(payload, at: 0),
                desiredHeight: Wire.readU32LE(payload, at: 4),
                desiredFps: Wire.readU32LE(payload, at: 8),
                desiredBitrate: Wire.readU32LE(payload, at: 12),
                codec: Wire.readU32LE(payload, at: 16),
                scaleFactor: Wire.readU32LE(payload, at: 20),
                flags: header.flags
            )
            stateLock.lock()
            clientAudioEnabled = (header.flags & LRDP_HELLO_FLAG_ENABLE_AUDIO) != 0
            stateLock.unlock()
            delegate?.serverDidConnectClient(self, hello: info)

        case LRDP_MSG_REQUEST_IDR.rawValue:
            delegate?.serverDidRequestIDR(self)

        case LRDP_MSG_RESIZE_REQUEST.rawValue:
            guard payload.count >= 16 else { return }
            let resize = ResizeInfo(
                width: Wire.readU32LE(payload, at: 0),
                height: Wire.readU32LE(payload, at: 4),
                scaleFactor: Wire.readU32LE(payload, at: 8),
                fps: Wire.readU32LE(payload, at: 12)
            )
            delegate?.serverDidRequestResize(self, resize: resize)

        case LRDP_MSG_MOUSE_MOVE.rawValue:
            guard payload.count >= 12 else { return }
            let nx = Wire.readFloatLE(payload, at: 0)
            let ny = Wire.readFloatLE(payload, at: 4)
            delegate?.serverDidReceiveMouseMove(self, normX: nx, normY: ny)

        case LRDP_MSG_MOUSE_BUTTON.rawValue:
            guard payload.count >= 16 else { return }
            let nx = Wire.readFloatLE(payload, at: 0)
            let ny = Wire.readFloatLE(payload, at: 4)
            let btn = payload[payload.startIndex + 8]
            let down = payload[payload.startIndex + 9] != 0
            let clicks = Wire.readU32LE(payload, at: 12)
            delegate?.serverDidReceiveMouseButton(self, normX: nx, normY: ny, button: btn, down: down, clickCount: clicks)

        case LRDP_MSG_MOUSE_WHEEL.rawValue:
            guard payload.count >= 16 else { return }
            let nx = Wire.readFloatLE(payload, at: 0)
            let ny = Wire.readFloatLE(payload, at: 4)
            let dx = Wire.readI32LE(payload, at: 8)
            let dy = Wire.readI32LE(payload, at: 12)
            delegate?.serverDidReceiveMouseWheel(self, normX: nx, normY: ny, deltaX: dx, deltaY: dy)

        case LRDP_MSG_KEY_EVENT.rawValue:
            guard payload.count >= 8 else { return }
            let scan = Wire.readU16LE(payload, at: 0)
            let vk = Wire.readU16LE(payload, at: 2)
            let flags = Wire.readU32LE(payload, at: 4)
            delegate?.serverDidReceiveKeyEvent(self, scanCode: scan, vkCode: vk, flags: flags)

        case LRDP_MSG_UNICODE_EVENT.rawValue:
            guard payload.count >= 4 else { return }
            let unit = Wire.readU16LE(payload, at: 0)
            let down = payload[payload.startIndex + 2] != 0
            delegate?.serverDidReceiveUnicodeEvent(self, utf16Unit: unit, down: down)

        case LRDP_MSG_CURSOR_MODE.rawValue:
            guard payload.count >= 1 else { return }
            let show = payload[payload.startIndex] != 0
            delegate?.serverDidSetCursorMode(self, showServerCursor: show)

        case LRDP_MSG_CLIPBOARD_TEXT.rawValue:
            if let text = String(data: payload, encoding: .utf8) {
                delegate?.serverDidReceiveClipboardText(self, text: text)
            }

        case LRDP_MSG_PING.rawValue:
            guard payload.count >= 16 else { return }
            let clientTs = Wire.readU64LE(payload, at: 0)
            var pong = Data(capacity: 16)
            Wire.appendU64LE(&pong, clientTs)
            Wire.appendU64LE(&pong, monotonicTimeUs())
            sendControlPacket(type: LRDP_MSG_PONG, payload: pong)

        default:
            break
        }
    }

    private func nextSeq() -> UInt32 {
        stateLock.lock()
        sendSeq &+= 1
        let s = sendSeq
        stateLock.unlock()
        return s
    }

    func sendControlPacket(type: LrdpMsgType, flags: UInt32 = 0, payload: Data) {
        stateLock.lock()
        let fd = clientFd
        let gen = clientGeneration
        stateLock.unlock()
        guard fd >= 0 else { return }

        let pkt = Wire.makePacket(type: type, flags: flags, seq: nextSeq(), payload: payload)
        sendQueue.async { [weak self] in
            guard let self = self else { return }
            self.stateLock.lock()
            let valid = (self.clientFd == fd && self.clientGeneration == gen)
            self.stateLock.unlock()
            guard valid else { return }
            _ = self.writeAll(fd: fd, data: pkt)
        }
    }

    func sendServerHello(width: UInt32, height: UInt32, logicalWidth: UInt32, logicalHeight: UInt32, fps: UInt32, codec: LrdpCodec = LRDP_CODEC_H264, isVirtual: Bool) {
        let payload = Wire.makeServerHelloPayload(
            width: width,
            height: height,
            logicalWidth: logicalWidth,
            logicalHeight: logicalHeight,
            fps: fps,
            codec: codec,
            isVirtual: isVirtual
        )
        sendControlPacket(type: LRDP_MSG_SERVER_HELLO, payload: payload)
    }

    func sendAudioPcm(_ pcmData: Data) {
        guard !pcmData.isEmpty else { return }
        stateLock.lock()
        let active = (clientFd >= 0 && clientAudioEnabled)
        stateLock.unlock()
        guard active else { return }

        var payload = Data(capacity: 16 + pcmData.count)
        Wire.appendU64LE(&payload, monotonicTimeUs())
        Wire.appendU32LE(&payload, 48000)
        Wire.appendU16LE(&payload, 2)
        Wire.appendU16LE(&payload, 16)
        payload.append(pcmData)
        sendControlPacket(type: LRDP_MSG_AUDIO_PCM, payload: payload)
    }

    func sendClipboardText(_ text: String) {
        guard let data = text.data(using: .utf8) else { return }
        sendControlPacket(type: LRDP_MSG_CLIPBOARD_TEXT, payload: data)
    }

    func sendVideoFrame(_ frame: EncodedFrame, requestIDRCallback: @escaping () -> Void) {
        stateLock.lock()
        let fd = clientFd
        let gen = clientGeneration
        if fd < 0 {
            stateLock.unlock()
            return
        }
        frameIndex &+= 1
        let fidx = frameIndex
        sendSeq &+= 1
        let seq = sendSeq
        stateLock.unlock()

        backlogLock.lock()
        if pendingFrames >= maxPendingFrames && !frame.isKeyFrame {
            needKeyframeRecovery = true
            backlogLock.unlock()
            requestIDRCallback()
            return
        }
        if needKeyframeRecovery && !frame.isKeyFrame {
            backlogLock.unlock()
            return
        }
        var frameFlags: UInt32 = frame.isKeyFrame ? LRDP_FRAME_FLAG_KEYFRAME : 0
        if frame.codec.isHevc { frameFlags |= LRDP_FRAME_FLAG_HEVC }
        if frame.codec.is10Bit { frameFlags |= LRDP_FRAME_FLAG_10BIT }
        if needKeyframeRecovery && frame.isKeyFrame {
            frameFlags |= LRDP_FRAME_FLAG_DISCONTINUITY
            needKeyframeRecovery = false
        }
        pendingFrames += 1
        backlogLock.unlock()

        let pkt = Wire.makeVideoFramePacket(
            seq: seq,
            captureTimeUs: frame.captureTimeUs,
            encodeTimeUs: frame.encodeTimeUs,
            width: frame.width,
            height: frame.height,
            frameIndex: fidx,
            frameFlags: frameFlags,
            annexBData: frame.annexB
        )

        sendQueue.async { [weak self] in
            guard let self = self else { return }
            defer {
                self.backlogLock.lock()
                self.pendingFrames = max(0, self.pendingFrames - 1)
                self.backlogLock.unlock()
            }
            self.stateLock.lock()
            let valid = (self.clientFd == fd && self.clientGeneration == gen)
            self.stateLock.unlock()
            guard valid else { return }
            if !self.writeAll(fd: fd, data: pkt) {
                Darwin.shutdown(fd, SHUT_RDWR)
            }
        }
    }
}
