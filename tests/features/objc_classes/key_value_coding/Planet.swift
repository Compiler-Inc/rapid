import Foundation

final class Moon: NSObject {
    @objc var title: String
    var secret = 5

    @objc init(title: String) {
        self.title = title
    }
}

@objcMembers
final class Planet: NSObject {
    var name: String
    var moonCount: Int
    var mass: Double
    var ringed: Bool
    var moon: Moon?
    private(set) var writes = 0

    var radius: Double = 10 {
        didSet { writes += 1 }
    }

    init(name: String, moonCount: Int, mass: Double, ringed: Bool) {
        self.name = name
        self.moonCount = moonCount
        self.mass = mass
        self.ringed = ringed
    }
}
