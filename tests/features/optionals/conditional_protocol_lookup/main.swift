extension Equatable {
    func rank() -> Int { 3 }
}

struct Payload {
    func rank() -> Int { 7 }
}

struct Record: Equatable {
    let value: Int
    func rank() -> Int { value }
}

var payload: Payload! = Payload()
print(payload.rank())
var record: Record! = Record(value: 9)
print(record.rank())
record = nil
print(record.rank())
