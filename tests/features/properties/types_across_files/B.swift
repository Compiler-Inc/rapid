final class Settings: Sendable {
    static let main = Settings(limit: 12)
    let limit: Int
    init(limit: Int) { self.limit = limit }
}

final class Step1: Sendable {
    static let main = Step1()
    let value = Step2.main.value + 1
}

final class Step2: Sendable {
    static let main = Step2()
    let value = Step3.main.value + 2
}

final class Step3: Sendable {
    static let main = Step3()
    let value = Step4.main.value + 3
}

final class Step4: Sendable {
    static let main = Step4()
    let value = Step5.main.value + 4
}

final class Step5: Sendable {
    static let main = Step5()
    let value = Step6.main.value + 5
}

final class Step6: Sendable {
    static let main = Step6()
    let value = Step7.main.value + 6
}

final class Step7: Sendable {
    static let main = Step7()
    let value = 100
}
