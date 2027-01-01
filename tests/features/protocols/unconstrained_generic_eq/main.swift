print(eq(Plain(x: 1), Plain(x: 2)))
print(eq(Hashed(x: 1), Hashed(x: 2)), Hashed(x: 1).hashValue == Hashed(x: 1).hashValue)
print(eq(Custom(x: 1), Custom(x: 2)), eq(Custom(x: 1), Custom(x: 1)))
print(eq(Bare.a, Bare.b))
