struct First {
    let kept: (() -> Int)?
    init(make: @escaping () -> Int) { print("escaping"); kept = make }
    init(content: () -> Int) { print("not"); kept = nil }
}

struct Second {
    init(content: () -> Int) { print("not") }
    init(make: @escaping () -> Int) { print("escaping") }
}

func plain(_ body: () -> Int) -> Int { body() }

/* A function that may not escape can be given only to the second. */
func inside(_ body: () -> Int) -> Int { plain(body) + plain { 2 } }
