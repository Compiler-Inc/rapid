#if hasFeature(LibraryEvolution)
public func f() -> Int { 1 }
#else
public func f() -> Int { 2 }
#endif
