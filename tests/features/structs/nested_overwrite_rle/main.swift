struct Inner { var x: Int; var y: Double; var tag: String }
struct Outer { var head: Int; var inner: Inner; var tail: Bool }

func runSimple() -> String {
    var o = Outer(head: 24, inner: Inner(x: -6, y: 0.5, tag: "a"), tail: true)
    var acc = 0
    for i in 0..<5 {
        o.inner.x = (o.inner.x + i * 6) % 4099
        if i % 3 == 0 {
            let saved = o.inner
            o.inner = Inner(x: o.head + i, y: saved.y + 1.5, tag: saved.tag + "a")
            o.tail = !o.tail
        } else {
            o.head = (o.head + o.inner.x) % 4099
        }
        acc = (acc + o.head + (o.tail ? o.inner.x : -o.inner.x)) % 4099
    }
    return "\(o.head)|\(o.inner.x)|\(acc)"
}

func runNested() -> String {
    var o = Outer(head: 11, inner: Inner(x: 3, y: 1.0, tag: "s"), tail: true)
    var acc = 0
    for i in 0..<4 {
        for j in 0..<3 {
            o.inner.x = (o.inner.x + i * 5 + j) % 4099
            if (i + j) % 2 == 0 {
                let prev = o.inner
                o.inner = Inner(x: o.head + i + j * 3, y: prev.y + 0.5, tag: prev.tag + "z")
                o.tail = !o.tail
            }
            acc = (acc + (o.tail ? o.inner.x : -o.inner.x) + o.inner.x) % 4099
        }
        o.head = (o.head + o.inner.x) % 4099
    }
    return "\(o.head)|\(o.inner.x)|\(o.tail)|\(acc)"
}

print(runSimple())
print(runNested())
