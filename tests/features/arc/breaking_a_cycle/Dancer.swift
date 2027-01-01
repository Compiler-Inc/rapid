final class Dancer {
    let name: String
    var partner: Dancer?
    var onFinish: (() -> Void)?

    init(name: String) {
        self.name = name
    }

    func finish() {
        onFinish?()
        onFinish = nil
        partner = nil
    }

    deinit {
        print("\(name) leaves")
    }
}
