// Where a closure may take a pair apart: given to a parameter, but not kept in a variable.
func one(_ f: ((Int, Int)) -> Int) -> Int { f((3, 4)) }

func fail(_ no: Bool) throws -> Int {
    struct Wrong: Error {}
    if no { throw Wrong() }
    return 5
}


// A closure that is called where it stands keeps nothing.
func total(_ f: () throws -> Int) rethrows -> Int { try { try f() + 1 }() }
