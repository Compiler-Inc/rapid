func build<S: Sequence, C: RangeReplaceableCollection>(_ input: S) -> C where C.Element == S.Element {
    C(input)
}
func build<S: Sequence>(_ input: S) -> [S.Element] { Array(input) }
let copy = { (values: [Int]) in build(values) }
let explicit: ([Int]) -> ContiguousArray<Int> = { build($0) }
print(copy([1, 2]), explicit([3, 4]))
