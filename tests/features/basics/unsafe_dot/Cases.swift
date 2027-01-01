struct Box {
    let value: Int
    init(_ value: Int) { self.value = value }
    static func make(_ x: Int) -> Box { Box(x * 10) }
    func bumped() -> Int { value + 1 }
}

func take(_ b: Box) -> Int { b.value }

func checkUnsafeDot() -> String {
    let a: Box = unsafe .init(1)
    let b: Box = unsafe/*.c*/.init(2)
    let c: Box = unsafe .make(3)
    let d: Box = unsafe/*.c*/.make(4)
    let e = take(unsafe .init(5))

    let unsafe = Box(9)
    let f = unsafe.value
    let g = unsafe . value
    let h = unsafe ./*c*/value
    let i = unsafe
        .value
    let j = unsafe.bumped()
    let k: Box = unsafe .init(7)

    let pair = (11, 22)
    let l: Int = {
        let unsafe = pair
        return unsafe . 0
    }()

    return "\(a.value) \(b.value) \(c.value) \(d.value) \(e) \(f) \(g) \(h) \(i) \(j) \(k.value) \(l)"
}
