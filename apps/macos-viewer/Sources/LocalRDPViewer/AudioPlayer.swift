import Foundation
import AVFoundation

/// Low-latency 48kHz stereo 16-bit PCM audio player for macOS Viewer.
final class MacAudioPlayer {
    private let engine = AVAudioEngine()
    private let player = AVAudioPlayerNode()
    private let format = AVAudioFormat(commonFormat: .pcmFormatInt16, sampleRate: 48000, channels: 2, interleaved: true)!
    private var started = false

    func start() {
        guard !started else { return }
        engine.attach(player)
        engine.connect(player, to: engine.mainMixerNode, format: format)
        do {
            try engine.start()
            player.play()
            started = true
        } catch {}
    }

    func pushPcm(_ data: Data) {
        guard started, data.count >= 4 else { return }
        let frames = AVAudioFrameCount(data.count / 4)
        guard let buf = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: frames) else { return }
        buf.frameLength = frames
        data.withUnsafeBytes { raw in
            if let src = raw.baseAddress, let dst = buf.int16ChannelData?[0] {
                memcpy(dst, src, Int(frames) * 4)
            }
        }
        player.scheduleBuffer(buf, completionHandler: nil)
    }

    func stop() {
        if started {
            player.stop()
            engine.stop()
            started = false
        }
    }
}
