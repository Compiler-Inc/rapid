func spin(_ dial: Dial, times: Int) -> Dial {
    var d = dial
    var i = 0
    while i < times {
        d.turn()
        i += 1
    }
    return d
}

func free(_ dial: Dial) -> Bool {
    return dial.isFree(3)
}
