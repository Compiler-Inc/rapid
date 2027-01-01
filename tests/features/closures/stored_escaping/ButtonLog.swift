final class ButtonLog {
    private(set) var lines: [String] = []
    var sum = 0

    func attach(to button: Button, prefix: String) {
        button.observe { text in
            self.lines.append(prefix + text)
        }
    }

    func countTaps(of button: Button) {
        let previous = button.onTap
        button.onTap = { value in
            previous?(value)
            self.sum += value
        }
    }
}
