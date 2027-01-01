let steps: [Step] = [.add(9, 4), .scale(0.5, 7), .negate(3), .clear, .stop]
print(steps.map(result), steps)
print(result(add(1, 2)), result(negate(0)), result(stop()), add(5, 6), negate(8), stop())
print(total(), shapeCode(), Shape.line, Move.by(1, 2))
