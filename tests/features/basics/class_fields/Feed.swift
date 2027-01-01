func feed(_ meter: Meter, times: Int) {
    var i = 0
    while i < times {
        meter.add(11)
        i += 1
    }
}
