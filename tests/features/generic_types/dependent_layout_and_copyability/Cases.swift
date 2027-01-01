protocol ValueSource {
    associatedtype Item
    func read() -> Item
}

struct ByteSource: ValueSource {
    let byte: UInt8
    func read() -> UInt8 { byte }
}

final class RefPayload {
    let id: Int
    init(_ id: Int) { self.id = id }
}

// Generic tag-only and all-indirect enums whose payload class/triviality must not depend on unrelated generic arguments.
enum MarkerEnum<T> {
    case alpha
    case beta(Int)
}

indirect enum LinkedEnum<T> {
    case empty
    case node(T, LinkedEnum<T>)
}

// Generic structs constrained by same-type requirements.
struct Slot<T> {
    var value: T
}

extension Slot where T == Int {
    mutating func bump() -> T {
        var copy = value
        copy += 1
        value = copy
        return value
    }
}

extension Slot where T == RefPayload {
    func idValue() -> Int {
        let local = value
        return local.id
    }
}

// Concrete noncopyable wrapper and plain generic wrapper.
struct Token: ~Copyable {
    var code: Int
}

struct OwnedToken: ~Copyable {
    var item: Token
}

struct CopyBox<T> {
    var item: T
}

func readCopyBox(_ box: CopyBox<Int>) -> Int {
    let second = box
    return second.item
}

func readOwnedMove(_ box: consuming OwnedToken) -> Int {
    let moved = consume box
    return moved.item.code
}

func readGenericOptional<T>(_ x: T?) -> Int {
    var slot: T? = x
    let copy = slot
    slot = nil
    return copy != nil ? 1 : 0
}

func readOpenedValue(_ src: any ValueSource) -> Int {
    let item: Any? = src.read()
    return item != nil ? 1 : 0
}

func readLinkedDepth<T>(_ list: LinkedEnum<T>) -> Int {
    switch list {
    case .empty:
        return 0
    case .node(_, let rest):
        return 1 + readLinkedDepth(rest)
    }
}

func readMarker<T>(_ m: MarkerEnum<T>) -> Int {
    switch m {
    case .alpha:
        return 0
    case .beta(let n):
        return n
    }
}

func runDependentLayout() -> String {
    let m1: MarkerEnum<ByteSource> = .beta(9)
    let m2: MarkerEnum<RefPayload> = .alpha
    let l: LinkedEnum<Int> = .node(1, .node(2, .empty))

    var sInt = Slot(value: 4)
    let bumped = sInt.bump()
    let sRef = Slot(value: RefPayload(12))

    let cVal = readCopyBox(CopyBox(item: 15))
    let mVal = readOwnedMove(OwnedToken(item: Token(code: 21)))
    let optSome = readGenericOptional(ByteSource(byte: 7))
    let optNone = readGenericOptional(nil as Int?)
    let opened = readOpenedValue(ByteSource(byte: 3))

    return "\(readMarker(m1)),\(readMarker(m2)) \(readLinkedDepth(l)) \(bumped),\(sRef.idValue()) \(cVal),\(mVal) \(optSome),\(optNone) \(opened)"
}
