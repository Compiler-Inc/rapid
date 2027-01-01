enum Message {
    case text(String)
    case number(Int, unit: String?)
    case ping
}

func textOnly(_ message: Message) -> String {
    if case .text(let body) = message {
        return body
    }
    return "-"
}

func amount(_ message: Message) -> Int {
    guard case .number(let value, _) = message, value > 0 else {
        return -1
    }
    return value
}

func isPing(_ message: Message) -> Bool {
    if case .ping = message { return true } else { return false }
}
