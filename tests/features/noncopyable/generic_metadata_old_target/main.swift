import Lib

public enum Part<A: Equatable, B: Equatable>: Equatable {
    case first(A)
    case second(B)
}

public struct HeadA: Equatable { public var id: Int }
public struct HeadB: Equatable { public var id: Int }

public struct Codec<In: Equatable, Out: Equatable>: Decoder, Equatable {
    public init() {}
}

func useRemovable<T: Removable>(_ r: T) -> String {
    r.tag()
}

let box = Box(Codec<Part<HeadA, Int>, Part<HeadB, String>>())
print(useRemovable(box))
