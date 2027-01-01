import Darwin

func makeTimevals() -> (timeval, timeval) {
    let zero = timeval()
    var t = timeval()
    t.tv_sec = 42
    return (zero, t)
}
