struct Token: ~Copyable {
    let number: Int
    deinit { print("token \(number) gone") }
}

enum Slot: ~Copyable {
    case empty
    case full(Token)
    case spare(Int)
}

func describe(_ slot: borrowing Slot) -> String {
    switch slot {
    case .empty: return "empty"
    case .full: return "full"
    case .spare: return "spare"
    }
}

func isFull(_ slot: borrowing Slot?) -> Bool {
    switch slot {
    case .some(.full): return true
    default: return false
    }
}

func isGone(_ token: borrowing Token?) -> Bool { token == nil }

func twice(_ number: Int) {
    let slot = Slot.full(Token(number: number))
    switch slot {
    case .full: print("first look")
    default: print("nothing")
    }
    switch slot {
    case .empty: print("nothing")
    case .full: print("second look")
    case .spare: print("nothing")
    }
    print("end of \(number)")
}

struct Shelf: ~Copyable {
    var slot = Slot.empty
    func kind() -> Int {
        switch slot {
        case .empty: return 0
        case .full: return 1
        case .spare: return 2
        }
    }
}
