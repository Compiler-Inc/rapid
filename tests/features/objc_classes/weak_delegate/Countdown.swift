import Foundation

@objc protocol CountdownDelegate: AnyObject {
    func countdown(_ countdown: Countdown, reached value: Int)
    func countdownFinished(_ countdown: Countdown)
}

final class Countdown: NSObject {
    let title: String
    private(set) var value: Int
    weak var delegate: (any CountdownDelegate)?

    init(title: String, from value: Int) {
        self.title = title
        self.value = value
    }

    func tick(by amount: Int) -> Bool {
        guard let delegate else { return false }
        value -= amount
        if value > 0 {
            delegate.countdown(self, reached: value)
        } else {
            delegate.countdownFinished(self)
        }
        return true
    }
}
