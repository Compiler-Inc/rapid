func counters() -> (() -> Int, () -> Int) {
    var count = 10
    let frozen = { [count] in count }
    let live = { count }
    count += 32
    return (frozen, live)
}

func keepAlive(_ meter: Meter) -> () -> Int {
    return { [meter] in
        meter.value -= 100
        return meter.value
    }
}
