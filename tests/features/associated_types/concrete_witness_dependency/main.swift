protocol Group { associatedtype Elements: Equatable }
struct Batch: Group { typealias Elements = [Int] }
protocol Source { associatedtype Output: Group }
struct Stream<Tag>: Source { typealias Output = Batch }

func equal<S: Source>(_: S, _ a: S.Output.Elements, _ b: S.Output.Elements) -> Bool {
    a == b
}

print(equal(Stream<Bool>(), [1], [1]), equal(Stream<Int>(), [1], [2]))
