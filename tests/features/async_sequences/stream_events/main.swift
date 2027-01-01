let all: [Event] = [.text("a"), .move(x: 1, y: 2), .move(x: 4, y: 0), .move(x: 3, y: 3), .stop, .text("z")]
print(await moves(all))
print(await story(all))
print(await present([1, nil, 3, nil]))
