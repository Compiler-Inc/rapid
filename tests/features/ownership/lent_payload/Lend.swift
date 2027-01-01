func local(_ again: Bool) {
    let slot = Slot.full(Token(number: 1))
    switch slot {
    case .full(let token): token.look()
    default: print("other")
    }
    print("behind the switch")
    if again { inspect(slot) }
    print("end of local")
}

func parameter(_ slot: borrowing Slot) -> Int {
    switch slot {
    case .full(let token): return token.number
    case .counted(let token, let count) where count > 2:
        inspect(slot)
        return token.number + count
    case .counted(let token, 2):
        token.look()
        return 2
    case .counted: return -1
    case .named(let label): return label.text.count
    case .spare(var number):
        number += 1
        return number
    case .empty: return 0
    }
}

func replaced(_ slot: inout Slot) {
    switch slot {
    case .full(let token): token.look()
    default: print("other")
    }
    slot = .empty
    print("replaced")
}

func givenAgain(_ moves: Bool) {
    var slot = Slot.full(Token(number: 2))
    if moves {
        switch consume slot {
        case .full(let token): use(token)
        default: break
        }
        slot = .empty
    }
    switch slot {
    case .full(let token): token.look()
    default: print("other")
    }
    slot = .full(Token(number: 3))
    print("given again")
}

func taken() {
    let slot = Slot.full(Token(number: 4))
    switch slot {
    case .full(var token):
        token.number += 10
        token.look()
    default: print("other")
    }
    print("taken")
}

func numberChanged() {
    let slot = Slot.full(Token(number: 5))
    switch slot {
    case .spare(var number):
        number += 1
        print(number)
    case .full(let token): token.look()
    default: print("other")
    }
    inspect(slot)
}

func nested(_ nest: borrowing Nest) {
    switch nest {
    case .slot(.full(let token)): token.look()
    case .slot(let slot): inspect(slot)
    case .none: print("none")
    }
}

func generic<Value: ~Copyable>(_ maybe: borrowing Maybe<Value>, _ body: (borrowing Value) -> Void) {
    switch maybe {
    case .value(let value): body(value)
    case .nothing: print("nothing")
    }
    print("end of generic")
}

func throwing(_ slot: borrowing Slot, _ fails: Bool) throws {
    switch slot {
    case .full(let token):
        try check(fails)
        token.look()
    default: print("other")
    }
}

func loop() {
    let slot = Slot.full(Token(number: 6))
    for turn in 0..<3 {
        switch slot {
        case .full(let token):
            token.look()
            if turn == 1 { return }
        default: break
        }
    }
}

func label(_ slot: borrowing Slot) -> Label? {
    switch slot {
    case .named(let label): return label
    default: return nil
    }
}

func total(_ shelf: inout Shelf) {
    switch shelf.slot {
    case .full(let token): shelf.total += token.number
    default: shelf.total = 0
    }
    print(shelf.total)
}

func held(_ holder: Holder) {
    switch holder.slot {
    case .full(let token): token.look()
    default: print("other")
    }
    holder.slot = .empty
}

extension Slot {
    func describe() {
        switch self {
        case .full(let token): token.look()
        case .spare(let number): print("spare \(number)")
        default: print("other")
        }
    }

    consuming func finish() {
        switch self {
        case .full(let token): token.look()
        default: print("other")
        }
        print("finished")
    }
}
