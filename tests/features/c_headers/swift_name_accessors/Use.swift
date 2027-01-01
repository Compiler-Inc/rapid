import SwiftNameAccessors

func runSwiftNameAccessors() -> String {
    var b = Box(value: 3)
    let first = b.doubled
    b.doubled = 20
    let g1 = globalCount
    globalCount = 99
    let g2 = globalCount
    return "\(first)\n\(b.value) \(b.doubled)\n\(g1)\n\(g2)"
}
