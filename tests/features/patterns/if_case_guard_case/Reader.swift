struct Inbox {
    var messages: [Message]
    var position = 0

    mutating func nextNumber() -> String? {
        while position < messages.count {
            let message = messages[position]
            position += 1
            guard case let .number(value, unit?) = message else {
                continue
            }
            return "\(value) \(unit)"
        }
        return nil
    }

    mutating func skipTexts() -> Int {
        var skipped = 0
        while position < messages.count, case .text(let body) = messages[position], body != "stop" {
            skipped += body.count
            position += 1
        }
        return skipped
    }
}

func inTeens(_ value: Int) -> Bool {
    if case 13...19 = value { return true }
    return false
}

func sum(_ inbox: Inbox) -> Int {
    var total = 0
    for message in inbox.messages {
        if !isPing(message), textOnly(message) == "-" {
            total += amount(message)
        }
    }
    return total
}
