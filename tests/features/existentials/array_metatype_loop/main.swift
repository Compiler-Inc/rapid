protocol Weighted {
    static var weight: Int { get }
}
struct Unit: Weighted { static var weight: Int { 1 } }
func sum(_ types: [Weighted.Type]) -> Int {
    var result = 0
    for type in types { result += type.weight }
    return result
}
print(sum([Unit.self, Unit.self]))
