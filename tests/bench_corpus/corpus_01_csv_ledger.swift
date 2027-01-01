import Darwin

// A chunk may end inside a CRLF, an escaped quote or a multibyte scalar.
struct LedgerReader {
    enum Phase {
        case start, bare, quoted, closing
    }

    var phase = Phase.start
    var field: [UInt8] = []
    var row: [String] = []
    var skipLF = false
    var rows = 0
    var totals: [String: Int] = [:]
    var digest: UInt64 = 0

    mutating func finishField() {
        row.append(String(decoding: field, as: UTF8.self))
        field.removeAll(keepingCapacity: true)
        phase = .start
    }

    mutating func finishRow() {
        finishField()
        precondition(row.count == 5)
        let account = row[1]
        let cents = Int(row[2])!
        let quantity = Int(row[3])!
        let balance = (totals[account] ?? 0) + cents * quantity
        totals[account] = balance

        digest = digest &* 65599 &+ UInt64(Int(row[0])!)
        digest ^= UInt64(bitPattern: Int64(balance))
        for byte in row[4].utf8 {
            digest = (digest ^ UInt64(byte)) &* 1099511628211
        }
        rows += 1
        row.removeAll(keepingCapacity: true)
    }

    mutating func consume(_ bytes: ArraySlice<UInt8>) {
        for byte in bytes {
            if skipLF {
                skipLF = false
                if byte == 10 { continue }
            }
            switch phase {
            case .quoted:
                if byte == 34 {
                    phase = .closing
                } else {
                    field.append(byte)
                }
                continue
            case .closing:
                if byte == 34 {
                    field.append(34)
                    phase = .quoted
                    continue
                }
                precondition(byte == 44 || byte == 13 || byte == 10)
            case .start:
                if byte == 34 {
                    phase = .quoted
                    continue
                }
            case .bare:
                precondition(byte != 34)
            }

            if byte == 44 {
                finishField()
            } else if byte == 10 || byte == 13 {
                finishRow()
                skipLF = byte == 13
            } else {
                phase = .bare
                field.append(byte)
            }
        }
    }

    mutating func finish() -> UInt64 {
        precondition(phase != .quoted)
        if !row.isEmpty || phase != .start { finishRow() }
        return digest ^ UInt64(totals.count) ^ (UInt64(rows) << 32)
    }
}

func makeLedger(_ count: Int) -> [UInt8] {
    let notes = [
        "transfer", "\"refund, partial\"", "\"said \"\"yes\"\"\"",
        "\"split\r\nacross rows\"", "", "\"café\"", "\"\""
    ]
    var text = ""
    text.reserveCapacity(count * 40)
    for index in 0..<count {
        if index > 0 { text += index % 5 == 0 ? "\n" : "\r\n" }
        let account = (index * 29 + index / 71) % 137
        let cents = (index * 367) % 9001 - 4500
        let units = 1 + index % 13
        let suffix = notes[index % notes.count]
        text += "\(index),acct-\(account),\(cents),\(units),\(suffix)"
    }
    return Array(text.utf8)
}

@inline(never)
func reconcile(_ ledger: [UInt8], count: Int) -> UInt64 {
    var result: UInt64 = 0
    for chunk in [31, 127, 2048] {
        var reader = LedgerReader()
        var position = 0
        while position < ledger.count {
            let limit = min(ledger.count, position + chunk)
            reader.consume(ledger[position..<limit])
            position = limit
        }
        let digest = reader.finish()
        precondition(reader.rows == count && reader.totals.count == 137)
        if result != 0 { precondition(digest == result) }
        result = digest
    }
    return result
}

let rowCount = 9000
let ledger = makeLedger(rowCount)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = reconcile(ledger, count: rowCount)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
