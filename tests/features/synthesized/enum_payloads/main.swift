let script: [Command] = [
    .stop, .move(.east, steps: 4), .say("hello there"), .move(.east, steps: 4),
    .move(.west, steps: 4), .move(.east, steps: -4), .wait(seconds: 0.5), .resume,
    .repeated([.stop, .say("x")]), .stop, .repeated([.stop, .say("y")]), .say("hello there"),
]
print(countEqual(script, to: .stop), countEqual(script, to: .resume))
print(countEqual(script, to: .move(.east, steps: 4)), countEqual(script, to: .move(.north, steps: 4)))
print(countEqual(script, to: .say("hello there")), countEqual(script, to: .say("")))
print(countEqual(script, to: .repeated([.stop, .say("y")])), countEqual(script, to: .repeated([])))
print(withoutRepeats(script).count, withoutRepeats(script)[4] == .move(.east, steps: -4))
print(opposite(.north, .south), opposite(.east, .north), opposite(.west, .east))
