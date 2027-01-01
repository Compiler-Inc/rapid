func ofInt() -> Any.Type { let kind = Int.self; return type(of: kind) }
func ofBox() -> Any.Type { let kind = Box<Int>.self; return type(of: kind) }
func ofAny() -> Any.Type { let kind = Any.self; return type(of: kind) }
func ofShape() -> Any.Type { let kind: Shape.Protocol = (any Shape).self; return type(of: kind) }
func ofPair() -> Any.Type { let kind = (Int, String).self; return type(of: kind) }
func ofNamed() -> Any.Type { let kind = (x: Int, y: Box<Side>).self; return type(of: kind) }
func ofVoid() -> Any.Type { let kind = Void.self; return type(of: kind) }
func ofFunction() -> Any.Type { let kind = ((Int) -> String).self; return type(of: kind) }
func ofOptional() -> Any.Type { let kind = Int?.self; return type(of: kind) }
func ofSide() -> Any.Type { var kind = Side.self; kind = Side.self; return type(of: kind) }
func ofAnimal() -> Any.Type { let kind = Animal.self; return type(of: kind) }
func ofCat() -> Any.Type { let kind: Animal.Type = Cat.self; return type(of: kind) }
func ofTwice() -> Any.Type { let kind = Int.self; let twice = type(of: kind); return type(of: twice) }
func asAny() -> Any.Type { let kind = Int.self; return kind }
func asShape() -> any Shape.Type { let kind = Square.self; return kind }
