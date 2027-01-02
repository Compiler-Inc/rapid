final class Tracker {
    var live = 0
    var visits = 0
}

final class Ticket {
    let owner: Tracker
    let number: Int

    init(_ owner: Tracker, _ number: Int) {
        self.owner = owner
        self.number = number
        owner.live += 1
    }
    deinit { owner.live -= 1 }
}

protocol Source {
    associatedtype Item
    consuming func get() -> Item
}

struct Holder<T>: Source {
    let ticket: Ticket
    let item: T

    func get() -> T {
        ticket.owner.visits += 1
        return item
    }
}

struct Single: Source {
    let ticket: Ticket
    func get() -> Ticket {
        ticket.owner.visits += 1
        return ticket
    }
}

@inline(never)
func fetch<S: Source>(_ source: S) -> S.Item {
    source.get()
}

@inline(never)
func check(_ owner: Tracker) {
    let ticket = Ticket(owner, 9)
    let source = Single(ticket: ticket)
    let a = fetch(source)
    let b = fetch(source)
    precondition(a === b && a.number == 9)
    precondition(fetch(Holder(ticket: ticket, item: 12)) == 12)
    withExtendedLifetime(ticket) {
        precondition(owner.live == 1 && owner.visits == 3)
    }
}

let owner = Tracker()
check(owner)
precondition(owner.live == 0)

enum Batch<T>: Sequence {
    case items([T])

    func makeIterator() -> IndexingIterator<[T]> {
        switch self {
        case .items(let values):
            return values.makeIterator()
        }
    }
}

@inline(never)
func first<S: Sequence>(_ input: S) -> S.Element? {
    var iterator = input.makeIterator()
    return iterator.next()
}

@inline(never)
func checkBatch(_ owner: Tracker) {
    let source = Batch.items([Ticket(owner, 4), Ticket(owner, 6)])
    let a = first(source)
    let b = first(source)
    precondition(a === b && b?.number == 4)
}
checkBatch(owner)
precondition(owner.live == 0)
print("ok")
