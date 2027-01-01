protocol Animated {
    associatedtype Data
    var data: Data { get set }
}

struct Pair<A, B> {
    var first: A
    var second: B
}

private struct Bubble: Animated {
    var width: Double
    var height: Double

    var data: Pair<Double, Double> {
        get { Pair(first: width, second: height) }
        set {
            width = newValue.first
            height = newValue.second
        }
    }
}

struct Outer {
    fileprivate struct Wave<T>: Animated {
        var items: [T]
        var data: [T] { get { items.reversed() } set { items = newValue.reversed() } }
    }

    private enum Phase: Animated {
        case up, down(String)
        var data: String {
            get { if case .down(let s) = self { s } else { "" } }
            set { self = newValue.isEmpty ? .up : .down(newValue) }
        }
    }

    func names() -> [String] {
        var p = Phase.up
        change(&p) { $0 += "wind" }
        var w = Wave(items: [1, 2, 3])
        change(&w) { $0.append(0) }
        return [p.data, "\(w.items)"]
    }
}

// Only the setter is hidden, and one that an extension of the type adds.
struct Level {
    fileprivate var raw = 1
}

private protocol HasRaw {
    var data: Int { get set }
}

extension Level: HasRaw {
    fileprivate var data: Int { get { raw * 10 } set { raw = newValue / 10 } }
}

private func raise<T: HasRaw>(_ t: inout T) { t.data += 50 }

private func change<T: Animated>(_ t: inout T, _ body: (inout T.Data) -> Void) { body(&t.data) }

func bubble() -> String {
    var b = Bubble(width: 1.5, height: 2)
    change(&b) { $0.first += 1; $0.second *= 4 }
    var l = Level()
    raise(&l)
    return "\(b.width) \(b.height) \(l.raw)"
}
