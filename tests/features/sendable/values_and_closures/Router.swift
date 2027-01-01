func route(_ message: Message, rules: [Rule], settings: Settings) async -> Event {
    let task = Task.detached { () -> Event in
        for rule in rules where !rule.accepts(message) {
            return .dropped(id: message.id, reason: rule.name)
        }
        if message.body.isEmpty { return .quiet }
        var changed = message
        changed.body = settings.greeting + " " + message.body
        changed.urgency = (message.urgency ?? 0) + Double(settings.retries)
        return .arrived(changed)
    }
    return await task.value
}

func text(for event: Event) -> String {
    switch event {
    case .arrived(let message):
        return "arrived \(message.id) \(message.body) \(message.urgency ?? -1)"
    case .dropped(let id, let reason):
        return "dropped \(id) \(reason)"
    case .quiet:
        return "quiet"
    }
}

func shorterThan(_ limit: Int) -> Rule {
    return Rule(name: "shorter than \(limit)") { $0.body.count < limit }
}
