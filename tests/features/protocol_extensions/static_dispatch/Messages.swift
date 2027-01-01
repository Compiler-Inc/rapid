protocol Message {
    func body() -> String
}

extension Message {
    func body() -> String {
        return "default body"
    }

    // Not a requirement: the static type decides which one is called.
    func footer() -> String {
        return "default footer"
    }

    func rendered() -> String {
        return body() + " / " + footer()
    }
}

struct Invoice: Message {
    let amount: Int

    func body() -> String {
        return "owed \(amount)"
    }

    func footer() -> String {
        return "invoice footer \(amount)"
    }
}

struct Notice: Message {
    let urgent: Bool

    func footer() -> String {
        return urgent ? "act now" : "no hurry"
    }
}
