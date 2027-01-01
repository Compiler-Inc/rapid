import Foundation

print(1, makeUp(), makeZero(), makeMonth(), makeChosen(true), makeChosen(false), round(1.5), round(-1.5))
for r in rules { print(2, ruleNumber(r), isUp(r), ruleIf(r)) }
for p in parts { print(3, partNumber(p), partMaybe(p)) }
print(4, partMaybe(nil))
print(5, makeKey("k"), makeType(), makeData("d"))
for e in errors { print(6, errorName(e), errorText(e), errorKey(e)) }
print(7, catchIt("caught"))
print(8, encodeSeconds(), encodeText(), encodeOwn())
for p in pauses { print(9, pauseNumber(p)) }
print(10, makePause(2))
