let events: [Event] = [
    .tap(x: 3, y: -4), .key("h"), .wait(1.5), .key("i"), .tap(x: 20, y: 50), .wait(-9), .wait(0.25), .key("!"),
]
print(report(events))
print(tapSum(events))
print(report([]))
print(present([4, nil, -6, nil, nil, 11]), present([nil]))
print(onDiagonal([(2, 2), (0, 7), (5, 6), (-9, -9), (0, 0)]))
