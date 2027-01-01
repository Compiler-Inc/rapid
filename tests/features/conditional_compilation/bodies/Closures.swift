func each(_ xs: [Int], _ f: (Int) -> Void) { xs.forEach(f) }
func collect(_ xs: [Int]) -> [Int] {
    var out: [Int] = []
    each(xs) { x in
        #if os(macOS)
        let y = x * 2
        #else
        let y = x * 3
        #endif
        #if DEBUG
        print(y)
        #endif
        out.append(y)
    }
    let m = xs.map { x -> Int in
        #if os(macOS)
        return x + 1
        #else
        return x
        #endif
    }
    let k = xs.filter {
        #if os(macOS)
        $0 > 1
        #else
        $0 < 1
        #endif
    }
    return out + m + k
}
func empty() -> Int {
    var n = 0
    let f = { 
        #if DEBUG
        n += 1
        #endif
    }
    f()
    return n
}
