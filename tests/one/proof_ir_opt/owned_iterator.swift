final class Counts {
    var live = 0
}

final class Token {
    let counts: Counts
    let id: Int
    init(_ counts: Counts, _ id: Int) {
        self.counts = counts
        self.id = id
        counts.live += 1
    }
    deinit { counts.live -= 1 }
}

struct Record {
    let label: String
    let token: Token
}

@inline(never)
func pick(_ records: inout [Record], at index: Int) -> Record? {
    for record in records {
        records.removeAll()
        if record.token.id == index { return record }
    }
    return nil
}

@inline(never)
func lookup(_ counts: Counts, _ index: Int) -> String? {
    var records = [
        Record(label: "tiny", token: Token(counts, 1)),
        Record(label: "a long label with shared storage", token: Token(counts, 2)),
        Record(label: "three", token: Token(counts, 3))
    ]
    let chosen = pick(&records, at: index)
    precondition(records.isEmpty)
    return chosen?.label
}

let counts = Counts()
precondition(lookup(counts, 2) == "a long label with shared storage")
precondition(counts.live == 0)
precondition(lookup(counts, 1) == "tiny")
precondition(counts.live == 0)
precondition(lookup(counts, 4) == nil)
precondition(counts.live == 0)
