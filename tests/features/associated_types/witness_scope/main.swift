print(whole(Piece<Int>.self), Piece<String>.Part.self)
print(source(Shelf<Int>.self), whole(Shelf<String>.self))
print(source(Split<Int, String>.self), Split<Int, String>.Part.self)
specialized()
#if swift(<6)
print(whole(Child.self), Child.Part.self)
#endif
