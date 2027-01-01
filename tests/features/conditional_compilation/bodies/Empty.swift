enum State { case on, off
    #if NEVER
    case broken
    #elseif ALSO_NEVER
    case lost
    #endif
}
func t(_ s: State) -> Int {
    switch s {
    #if NEVER
    case .broken: return 1
    #endif
    case .on: return 2
    case .off:
        #if NEVER
        return 3
        #elseif ALSO_NEVER
        return 4
        #endif
        return 5
    }
}
func nothing(_ s: State) {
    switch s {
    case .on:
        #if NEVER
        print("x")
        #endif
    case .off: print("off")
    }
    if s == .on {
        #if NEVER
        print("y")
        #endif
    } else {
        #if NEVER
        print("z")
        #endif
    }
    for _ in 0..<2 {
        #if NEVER
        print("w")
        #endif
    }
}
