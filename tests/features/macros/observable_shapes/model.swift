import Observation

protocol Counting: AnyObject { var count: Int { get set } }

@Observable
final class Basket: Counting {
    struct Line: Equatable { var name: String; var amount = 1 }

    var count = 0 {
        didSet { if count < 0 { count = 0 } }
    }
    private(set) var lines: [Line] = []
    var owner: String?
    weak var parent: Basket?
    @ObservationIgnored var log: [String] = []
    @ObservationIgnored lazy var stamp = "s\(count)"
    let id: Int
    var isEmpty: Bool { lines.isEmpty }
    nonisolated(unsafe) static var made = 0

    init(id: Int) {
        self.id = id
        Basket.made += 1
    }

    func add(_ name: String) {
        if let i = lines.firstIndex(where: { $0.name == name }) {
            lines[i].amount += 1
        } else {
            lines.append(Line(name: name))
        }
        count += 1
        log.append(name)
    }
}

@Observable class Base { var a = 1 }
@Observable final class Derived: Base { var b = 2.5 }
