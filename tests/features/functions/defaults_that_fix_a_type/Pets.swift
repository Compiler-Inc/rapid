protocol Pet { var legs: Int { get } }
struct Cat: Pet { var legs = 4 }
struct Bird: Pet { var legs = 2 }

func legs<T: Pet>(_ a: T = Cat(), more: Int = 0) -> Int { a.legs + more }

func kind<T>(of a: T = Bird()) -> String where T: Pet { "\(T.self)" }
