protocol Tank {
    associatedtype Drop: Equatable
    associatedtype Drops: Collection where Drops.Element == Drop
    var drops: Drops { get }
    var capacity: Int { get }
}

struct RainTank: Tank {
    typealias Drop = Double
    var capacity: Int
    var drops: [Double]
}

struct NameTank: Tank {
    typealias Drop = String
    var sealed: Bool
    var drops: ArraySlice<String>
    var capacity: Int { return sealed ? drops.count : 50 }
}

struct RangeTank: Tank {
    typealias Drop = Int
    var drops: Range<Int>
    let capacity = 9
}
