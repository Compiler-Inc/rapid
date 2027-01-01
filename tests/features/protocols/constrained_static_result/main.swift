protocol SampleSource {}
protocol Scalable {
    static func scale(_ value: Int) -> Self
}

extension SampleSource where Self: FloatingPoint & Scalable {
    static func sample(_ code: Int) -> Self? {
        switch code {
        case 0: return .infinity
        case 1: return -.infinity
        case 2: return .nan
        case 3: return .none
        default: return .scale(code)
        }
    }
}

extension Double: SampleSource, Scalable {
    static func scale(_ value: Int) -> Double {
        Double(value) / 2
    }
}

print(Double.sample(0) == Double.infinity)
print(Double.sample(1) == -Double.infinity)
print(Double.sample(2)?.isNaN == true)
print(Double.sample(3) == nil)
print(Double.sample(9) ?? -1)
