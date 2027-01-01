var inbox = Inbox(messages: [
    .text("hello"), .text("you"), .text("stop"),
    .number(12, unit: nil), .ping, .number(-40, unit: "degrees"),
    .number(7, unit: "kilometres per hour"), .text("end"),
])
for message in inbox.messages {
    print(textOnly(message), amount(message), isPing(message))
}
print(sum(inbox))
print(inbox.skipTexts(), inbox.position)
print(inbox.nextNumber() ?? "none", inbox.position)
print(inbox.nextNumber() ?? "none", inbox.position)
print(inbox.nextNumber() ?? "none", inbox.position)
print(inTeens(12), inTeens(13), inTeens(19), inTeens(20))
