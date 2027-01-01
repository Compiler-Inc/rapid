protocol Layer {
    associatedtype Mark: Equatable
    var height: Int { get }
    var mark: Mark { get }
}

struct Ground: Layer {
    let height: Int
    var mark: Int { height * 10 }
}

/// Conforms only because of what lies below, so its table is made while the program runs.
struct Sheet<Below: Layer>: Layer {
    let below: Below
    let thickness: Int
    var height: Int { below.height + thickness }
    var mark: Below.Mark { below.mark }
}

struct Pair<Left, Right> {
    let left: Left
    let right: Right
}

extension Pair: Layer where Left: Layer, Right: Layer {
    var height: Int { max(left.height, right.height) + 1 }
    var mark: Right.Mark { right.mark }
}

func cover<Below: Layer>(_ below: Below, _ thickness: Int) -> some Layer {
    Sheet(below: below, thickness: thickness)
}

func beside<Left: Layer, Right: Layer>(_ left: Left, _ right: Right) -> some Layer {
    Pair(left: left, right: right)
}

extension Layer {
    func raised(_ by: Int) -> some Layer { cover(self, by) }
    var doubled: some Layer { beside(self, self) }
}

func measure<L: Layer>(_ layer: L) -> String {
    "\(layer.height) \(MemoryLayout<L>.size) \(layer.mark == layer.mark)"
}
