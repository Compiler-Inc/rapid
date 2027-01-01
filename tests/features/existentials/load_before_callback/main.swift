protocol Container {
    var values: [Int] { get set }
}
struct Bucket: Container {
    var values: [Int]
}
func ordered(_ original: (any Container)?) -> any Container {
    guard var copy = original, !copy.values.isEmpty else {
        return Bucket(values: [])
    }
    let sorted = copy.values.sorted { $0 > $1 }
    copy.values = sorted
    return copy
}
let original = Bucket(values: [1, 3, 2])
print(ordered(original).values, original.values)
