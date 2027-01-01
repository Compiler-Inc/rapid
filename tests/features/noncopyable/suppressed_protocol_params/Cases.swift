struct SliceRef: ~Escapable {
    let offset: Int
    @_lifetime(immortal)
    init(offset: Int) { self.offset = offset }
}

enum RefKind: ~Escapable {
    case empty
    case count(Int)
}

struct UnsendableToken: ~Sendable {
    let id: Int
}

struct NonBitwiseToken: ~BitwiseCopyable {
    let id: Int
}

func readSlice(_ ref: SliceRef) -> Int { ref.offset }
func readKind(_ kind: RefKind) -> Int {
    switch kind {
    case .empty: return 0
    case .count(let n): return n
    }
}
func readUnsendable(_ token: UnsendableToken) -> Int { token.id }
func readNonBitwise(_ token: NonBitwiseToken) -> Int { token.id }
