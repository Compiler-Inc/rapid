protocol Reading {
    init(_ n: Int)
    var value: Int { get }
}
protocol Calibrated {}

struct Raw: Reading {
    let value: Int
    init(_ n: Int) { value = n }
}

struct Scaled: Reading, Calibrated {
    let value: Int
    init(_ n: Int) { value = n }
}

struct Meter {
    func sample<T: Reading & Calibrated>(_ n: Int) throws -> T { T(10 * n) }
    func sample<T: Reading>(_ n: Int) throws -> T { T(n) }

    func read<T: Reading & Calibrated>(_ type: T.Type) throws -> T {
        return try sample(4)
    }
}

func collect<T: Reading>(_ n: Int) -> [T] { [T(n)] }
func collect<T: Reading>(_ n: Int) -> [T] where T: Calibrated { [T(n + 1)] }

let raw: Raw = try! Meter().sample(3)
let scaled: Scaled = try! Meter().sample(3)
let samples: [Scaled] = collect(6)
print(raw.value, scaled.value, try! Meter().read(Scaled.self).value)
print(samples[0].value)
