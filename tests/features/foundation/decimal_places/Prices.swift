import Foundation

/// The parts of a Decimal are bit fields and a C array.
struct Offer {
    var price: Decimal
    var intro: Decimal?
    var name: String
}

enum Charge {
    case once(Decimal)
    case monthly(Decimal, months: Int)
    case free
}

final class Basket {
    var total: Decimal = 0
    var charges: [Charge] = []
    static let limit = Decimal(100)

    func add(_ c: Charge) {
        charges.append(c)
        switch c {
        case .once(let d): total += d
        case .monthly(let d, let n): total += d * Decimal(n)
        case .free: break
        }
    }
}

func cheaper(_ a: Decimal, _ b: Decimal) -> Decimal { a < b ? a : b }

func both(_ a: Decimal, _ n: Int8) -> (Decimal, Int8) { (a, n) }

func first<T>(_ all: [T]) -> T? { all.first }

func each(_ d: Decimal, _ f: (Decimal) -> Decimal) -> Decimal { f(f(d)) }
