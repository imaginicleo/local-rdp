import Foundation
import AppKit

final class ClipboardSync {
    private let queue = DispatchQueue(label: "com.localrdp.clipboard")
    private var timer: DispatchSourceTimer?
    private var lastChangeCount: Int = NSPasteboard.general.changeCount
    private var lastInjectedText: String?
    private let onLocalChange: (String) -> Void

    init(onLocalChange: @escaping (String) -> Void) {
        self.onLocalChange = onLocalChange
    }

    func start() {
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now() + .milliseconds(400), repeating: .milliseconds(400))
        t.setEventHandler { [weak self] in
            self?.pollPasteboard()
        }
        timer = t
        t.resume()
    }

    func stop() {
        timer?.cancel()
        timer = nil
    }

    private func pollPasteboard() {
        let pb = NSPasteboard.general
        let cc = pb.changeCount
        guard cc != lastChangeCount else { return }
        lastChangeCount = cc
        guard let text = pb.string(forType: .string), !text.isEmpty else { return }
        if text == lastInjectedText {
            lastInjectedText = nil
            return
        }
        if text.utf8.count <= 2 * 1024 * 1024 {
            onLocalChange(text)
        }
    }

    func applyRemoteText(_ text: String) {
        queue.async { [weak self] in
            guard let self = self else { return }
            let pb = NSPasteboard.general
            if pb.string(forType: .string) == text { return }
            self.lastInjectedText = text
            pb.clearContents()
            pb.setString(text, forType: .string)
            self.lastChangeCount = pb.changeCount
        }
    }
}
