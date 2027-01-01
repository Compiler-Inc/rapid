import Foundation

final class Recorder: NSObject {
    struct Tokens { var first = 1 }

    nonisolated(unsafe) static var tokens = Tokens()
    private var other = 2
    private(set) var events: [Int] = []

    override func observeValue(forKeyPath keyPath: String?, of object: Any?,
                               change: [NSKeyValueChangeKey: Any]?, context: UnsafeMutableRawPointer?) {
        if context == &Recorder.tokens.first {
            events.append(1)
        } else if context == &other {
            events.append(2)
        }
    }

    func record(_ subject: Progress) {
        let path = "fractionCompleted"
        subject.addObserver(self, forKeyPath: path, options: .initial, context: &Recorder.tokens.first)
        subject.removeObserver(self, forKeyPath: path, context: &Recorder.tokens.first)
        subject.addObserver(self, forKeyPath: path, options: .initial, context: &other)
        subject.removeObserver(self, forKeyPath: path, context: &other)
        subject.completedUnitCount = 1
    }
}

let recorder = Recorder()
recorder.record(Progress(totalUnitCount: 2))
print(recorder.events)
