import Foundation

/// An Objective-C caller on another thread: language mode 6 stops it, mode 5 lets it through.
final class Panel: NSObject {
    nonisolated(unsafe) var shown = 0

    @objc @MainActor func show() { shown += 1 }

    func showElsewhere() -> Int {
        let thread = Thread(target: self, selector: #selector(show), object: nil)
        thread.start()
        while !thread.isFinished { usleep(1000) }
        return shown
    }
}
