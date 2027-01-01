let settings = Settings(retries: 6, greeting: "dear")
let rules = [shorterThan(12), Rule(name: "positive", accepts: { $0.id > 0 })]
let messages = [
    Message(id: 14, body: "reader", urgency: 0.5),
    Message(id: 15, body: "a very long message"),
    Message(id: -16, body: "short"),
    Message(id: 17, body: ""),
    Message(id: 18, body: "friend"),
]
for message in messages {
    print(text(for: await route(message, rules: rules, settings: settings)))
}
