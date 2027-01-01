func explain(_ a: Int, _ b: Int) -> String {
    switch divide(a, b) {
    case (let q, _, true):
        return "\(a) = \(b) * \(q)"
    case (0, let r, _):
        return "only rest \(r)"
    case (let q, let r, false):
        return "\(q) rest \(r)"
    }
}

func compare(_ left: (String, Int8, Double), _ right: (String, Int8, Double)) -> String {
    switch (left.0 == right.0, left.1 == right.1, left.2 == right.2) {
    case (true, true, true): return "same"
    case (false, true, true): return "names differ"
    case (true, false, _): return "codes differ \(left.1) \(right.1)"
    case (_, _, false): return "values differ \(left.2) \(right.2)"
    case (false, false, true): return "only value equal"
    }
}

func swapped(_ pair: (Int, String)) -> (String, Int) {
    let (number, name) = pair
    return (name, number)
}
