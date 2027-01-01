final class Tag {
    let number: Int
    init(_ number: Int) { self.number = number }
    deinit { print("tag \(number) gone") }
}

protocol Box {
    var number: Int { get }
    var next: any Box { get }
    func plus(_ other: Int) -> Int
}

struct Crate: Box {
    var tag: Tag
    var number: Int { tag.number }
    var next: any Box { Crate(tag: Tag(number + 100)) }
    func plus(_ other: Int) -> Int { number + other }
}

protocol Shared: AnyObject {
    var number: Int { get }
    func tag() -> Tag
}

final class Shelf: Shared {
    let number: Int
    init(_ number: Int) { self.number = number }
    func tag() -> Tag { Tag(number * 10) }
    deinit { print("shelf \(number) gone") }
}

struct Failure: Error {
    var tag: Tag
}

extension Error {
    var kind: Int { 7 }
}
