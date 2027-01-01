import CFNetwork

func equal(_ a: CFHTTPMessage?, _ b: CFHTTPMessage?) -> Bool {
    a == b
}

func lookup(_ value: CFHTTPMessage) -> Bool {
    let seen: Set<CFHTTPMessage> = [value]
    return seen.contains(value)
}

let message = CFHTTPMessageCreateEmpty(nil, true).takeRetainedValue()
print(equal(message, message), equal(message, nil), lookup(message))
