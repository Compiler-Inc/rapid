import Foundation

final class Panel: NSObject, CountdownDelegate {
    let countdown: Countdown
    private(set) var lines: [String] = []

    init(countdown: Countdown) {
        self.countdown = countdown
        super.init()
        countdown.delegate = self
    }

    func countdown(_ countdown: Countdown, reached value: Int) {
        lines.append("\(countdown.title) \(value)")
    }

    func countdownFinished(_ countdown: Countdown) {
        lines.append("\(countdown.title) done")
    }

    deinit {
        print("panel closed after \(lines.count) lines")
    }
}

func drive(_ countdown: Countdown) -> [String] {
    let panel = Panel(countdown: countdown)
    let results = [countdown.tick(by: 4), countdown.tick(by: 4), countdown.tick(by: 4)]
    let lines = withExtendedLifetime(panel) { panel.lines }
    return lines + results.map { "\($0)" }
}
