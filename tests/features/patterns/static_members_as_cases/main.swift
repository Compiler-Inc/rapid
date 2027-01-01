for level in [Level.low, .middle, .high, Level(value: 2)] { print(name(level), isHigh(level), inOptional(level)) }
for signal in [Signal.stop, .slow, .go(3), .go(4)] { print(text(signal), maybe(signal)) }
print(maybe(nil), inOptional(nil))
print(pair(.low, .stop), pair(.high, .go(1)), pair(.middle, .stop), pair(.low, .slow))
