struct Wrapper<T> {
    var value: T
}

extension Wrapper<Int> {
    private final class Holder<S: Sequence> where S.Element == Int {
        var total = 0
        init(_ seq: S) {
            for x in seq { total += x }
        }
    }

    func sum(_ values: [Int]) -> Int {
        Holder(values).total + value
    }
}

func runNestedInConstrainedExtension() -> Int {
    return Wrapper(value: 10).sum([1, 2, 3])
}
