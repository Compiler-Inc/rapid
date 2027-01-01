protocol OvenDelegate: AnyObject {
    var name: String { get }
    func oven(_ oven: Oven, reached degrees: Int)
    func ovenDidFinish(_ oven: Oven)
}

final class Oven {
    let model: String
    private(set) var degrees = 20
    weak var delegate: (any OvenDelegate)?

    init(model: String) {
        self.model = model
    }

    func heat(steps: Int) {
        for _ in 0..<steps {
            degrees += 45
            delegate?.oven(self, reached: degrees)
        }
        delegate?.ovenDidFinish(self)
    }

    var delegateName: String {
        return delegate?.name ?? "none"
    }
}
