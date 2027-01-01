import Constants

func showNumbers() {
    print(kPart, kShare, kThird, kReady, kLimit)
    print(kScale, kStep, LARGEST, RATIO, SHIFTED)
}

func showTexts() {
    print(TITLE, QUOTED)
    print(TITLE.count + QUOTED.count)
}

func showEnums() {
    print(next(Red).rawValue, next(Green).rawValue, Color(rawValue: 7) == Blue, Color(2) == Green)
    print(faster(.slow) == .fast, faster(.fast).rawValue, Mode(rawValue: 3) == .slow)
    let both: Parts = [.head, .tail]
    print(both.rawValue, both.contains(.tail), Parts(rawValue: 1) == .head)
}
