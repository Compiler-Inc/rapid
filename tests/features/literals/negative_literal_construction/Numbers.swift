struct Whole: ExpressibleByIntegerLiteral, Equatable {
    var value: Int64

    init() {
        self.value = 0
    }

    init(_ other: Whole) throws {
        self.value = other.value + 1000
    }

    init(integerLiteral value: Int64) {
        self.value = value
    }
}

struct Real: ExpressibleByFloatLiteral, Equatable {
    var value: Double

    init(_ other: Real) throws {
        self.value = other.value + 100.0
    }

    init(floatLiteral value: Double) {
        self.value = value
    }
}

func runNegativeLiterals() -> String {
    let a = Whole(-1)
    let b = Whole(-42)
    let c = Whole(7)
    let d = Real(-1.5)
    return "\(a.value) \(b.value) \(c.value) \(d.value)"
}
