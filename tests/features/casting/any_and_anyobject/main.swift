final class Stranger {}

for value in mixedValues() { print(name(value)) }
print(name(Mood.calm), name(Stranger()), name([4.5]))
let token = Token(id: -31)
let objects: [AnyObject] = [token, Stranger(), Token(id: 6)]
for object in objects { print(tokenID(object)) }
print(sameObject(token, objects[0]), sameObject(token, objects[2]), sameObject("x", token))
let boxed: Any = Size(width: 1.25, height: 100)
print((boxed as? Size)?.height ?? 0, boxed is Token, boxed as? Int ?? -5)
