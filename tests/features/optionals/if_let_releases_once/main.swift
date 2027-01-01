// Each value is used many times: a release too many frees it early, one too few keeps it alive.
struct Watch {
    weak var object: AnyObject?
}

func references() -> [Watch] {
    let one = Token(id: 1), two = Token(id: 2)
    for _ in 0..<5 {
        use(one)
        useOrTell(one)
        useTwice(two, one)
    }
    use(nil)
    useOrTell(nil)
    print(usesNow(one), usesNow(nil), usesOrZero(two), usesOrZero(nil))
    for _ in 0..<5 { _ = usesNow(two) + usesOrZero(one) }
    print(one.id, one.uses, two.id, two.uses)
    return [Watch(object: one), Watch(object: two)]
}

func strings() {
    let long = String(repeating: "on the heap ", count: 4)
    for _ in 0..<3 {
        say(long)
        sayOrDash(long)
        print(textOr(long, "other"), textElse(long, "other"))
    }
    say(nil)
    sayOrDash(nil)
    print(textOr(nil, "other"), textElse(nil, long))
    print(long.count, long)
}

func structs() -> Watch {
    let stamp = Stamp(id: 3), text = String(repeating: "gate ", count: 6)
    for _ in 0..<3 { usePass(stamp, text) }
    useNoPass()
    print(stamp.id, text)
    return Watch(object: stamp)
}

let tokens = references()
print("tokens freed:", tokens.map { $0.object == nil })
strings()
let stamp = structs()
print("stamp freed:", stamp.object == nil)
