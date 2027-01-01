final class Button {
    let title: String
    var onTap: ((Int) -> Void)?
    private var observers: [(String) -> Void] = []
    private(set) var taps = 0

    init(title: String, onTap: ((Int) -> Void)? = nil) {
        self.title = title
        self.onTap = onTap
    }

    func observe(_ observer: @escaping (String) -> Void) {
        observers.append(observer)
    }

    func tap() {
        taps += 1
        onTap?(taps * 11)
        for observer in observers {
            observer("\(title) \(taps)")
        }
    }
}
