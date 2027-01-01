protocol OptionLike {
    associatedtype Value: Sendable
}

final class MutableBox {
    var value: Int
    init(_ value: Int) { self.value = value }
}

struct BoxOption: OptionLike {
    typealias Value = MutableBox
}

func useOption<O: OptionLike>(_ opt: O) -> String {
    String(describing: O.self)
}

print(useOption(BoxOption()))
