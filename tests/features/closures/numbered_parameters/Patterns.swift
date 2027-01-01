enum Order { case number(Int), pair(Int, Int), none }

/// $1 stands only in a pattern.
let same: @Sendable (Int, Int) -> Bool = { switch $0 { case $1: return true; default: return false } }
let holds: @Sendable (Order, Int) -> Bool = { if case .number($1) = $0 { return true }; return false }
let ends: @Sendable (Order, Int) -> String = {
    guard case .pair(let first, $1) = $0 else { return "no" }
    return "from \(first)"
}
let maybe: @Sendable (Int?, Int) -> Bool = { if case $1? = $0 { return true } else { return false } }
let count: @Sendable ([Int], Int) -> Int = {
    var found = 0
    for case $1 in $0 { found += 1 }
    return found
}
