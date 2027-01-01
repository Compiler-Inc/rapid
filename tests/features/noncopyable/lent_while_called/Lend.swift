func lendOnePartGiveTheOther() {
    var rack = Rack(left: Reel(length: 1), right: Reel(length: 2), spare: 0)
    rack.spare = 7
    compare(rack.left, rack.right)
    print("rack has \(rack.spare)")
}

func newValueForClosure() {
    var reel = Reel(length: 10)
    scrap(reel)
    reel = Reel(length: 11)
    twice { reel.show() }
    print("end of new value")
}

func twoNewValuesForClosure() {
    var first = Reel(length: 20), second = Reel(length: 21)
    scrap(first)
    scrap(second)
    first = Reel(length: 22)
    second = Reel(length: 23)
    twice {
        first.show()
        second.show()
    }
    print("end of two")
}

func givenAwayAfterClosure() {
    var reel = Reel(length: 30)
    twice { reel.length += 1 }
    scrap(reel)
    print("end of given away")
}

func newValueBehindBranch(scrapFirst: Bool) {
    var reel = Reel(length: 60)
    if scrapFirst { scrap(reel) }
    reel = Reel(length: 61)
    twice { reel.show() }
    print("end of branch")
}
