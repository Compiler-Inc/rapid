func invoke(_ g: () -> Int) -> Int {
    g()
}

func chooseAndRun(_ pickFirst: Bool, _ fn: () -> Int) -> Int {
    let g: () -> Int = pickFirst ? { fn() + 1 } : { fn() + 10 }
    return invoke(g)
}

func chooseDirect(_ pickFirst: Bool, _ fn: () -> Int) -> Int {
    invoke(pickFirst ? { fn() * 2 } : { fn() * 3 })
}
