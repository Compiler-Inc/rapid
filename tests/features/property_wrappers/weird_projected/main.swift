// @propertyWrapper with projectedValue, inout mutation, generic composition
@propertyWrapper
struct Clamped<T: Comparable> {
    private var storage: T
    let range: ClosedRange<T>
    var history: [T] = []
    init(wrappedValue: T, _ range: ClosedRange<T>) {
        self.range = range
        let clamped = min(max(wrappedValue, range.lowerBound), range.upperBound)
        self.storage = clamped
        self.history = [clamped]
    }
    var wrappedValue: T {
        get { storage }
        set {
            let clamped = min(max(newValue, range.lowerBound), range.upperBound)
            storage = clamped
            history.append(clamped)
        }
    }
    var projectedValue: [T] { history }
}

struct Gauge {
    @Clamped(0...10) var level: Int = 15
    @Clamped(-5...5) var offset: Int = -20
}

func bump(_ x: inout Int, _ delta: Int) { x += delta }

var g = Gauge()
print("init=\(g.level),\(g.offset)")
bump(&g.level, -3)
bump(&g.level, -20)
bump(&g.level, 5)
bump(&g.offset, 100)
print("final=\(g.level),\(g.offset)")
print("h1=\(g.$level) h2=\(g.$offset)")
