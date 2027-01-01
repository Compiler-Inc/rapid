enum BadValue: Error { case unknown }

protocol Seed {
    static var seed: Self { get }
}

enum Mode: Int, Seed {
    case low = 1, high = 2
    static var seed: Self { .low }
}

extension Optional: Seed where Wrapped: Seed {
    static var seed: Self { nil }
}

struct Reader {
    func read<T: RawRepresentable>(_ n: Int) throws -> T where T.RawValue == Int {
        guard let value = T(rawValue: n) else { throw BadValue.unknown }
        return value
    }

    func read<T: RawRepresentable>(_ n: Int) throws -> [T] { [] }

    func lookup<T: RawRepresentable>(_ n: Int) -> T? where T.RawValue == Int {
        return try? self.read(n)
    }
}

func initial<T: Seed>() -> T { T.seed }
let good: Mode? = Reader().lookup(2)
let bad: Mode? = Reader().lookup(3)
let empty: Mode? = initial()
print(good == .high, bad == nil, empty == nil)
