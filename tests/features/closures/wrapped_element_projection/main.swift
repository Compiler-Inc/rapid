enum Part: Equatable {
    case number(Int), space
}
func build(_ values: [Int]) -> [Part] {
    var parts: [Part] = []
    parts.append(contentsOf: values.map { CollectionOfOne(.number($0)) }
        .joined(separator: CollectionOfOne(.space)))
    return parts
}
print(build([1, 2, 3]) == [.number(1), .space, .number(2), .space, .number(3)])
