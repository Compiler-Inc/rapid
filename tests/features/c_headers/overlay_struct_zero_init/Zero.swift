import Darwin

func checkZeroInit() -> Bool {
    var tv = timeval()
    let before = tv.tv_sec == 0 && tv.tv_usec == 0
    _ = gettimeofday(&tv, nil)
    return before
}
