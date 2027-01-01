let steps = [
    Step(order: 3, action: .move(x: 1.5, y: -20)),
    Step(order: 5, action: .rename("draft", -8)),
    Step(order: 7, action: .resize(to: Action.Size(width: 640, height: 48), animated: true)),
    Step(order: 9, action: .note(text: nil)),
    Step(order: 11, action: .note(text: "check twice")),
    Step(order: 13, action: .reset),
]
for text in try stepsText(steps) {
    let back = try step(from: text)
    print(text)
    print(back.order, label(for: back.action), steps.contains(back))
}
let bad = try? step(from: #"{"order":1,"action":{"jump":{}}}"#)
print(bad == nil)
