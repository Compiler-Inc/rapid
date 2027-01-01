func announce(_ floor: Int) {
    print("floor", floor)
}

func announceTwice(_ floor: Int) {
    announce(floor)
    announce(floor + 1)
}
