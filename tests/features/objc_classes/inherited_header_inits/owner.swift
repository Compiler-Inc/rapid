import Foundation

final class Owner {
    private let counter = Counter()
    let rules = Rules()
    let job = Job()

    func run() -> Int {
        job.start()
        counter.count += job.steps.count
        return counter.count
    }

    func format(_ number: Int) -> String {
        rules.minimumIntegerDigits = 3
        return rules.string(from: number as NSNumber) ?? "none"
    }
}

func lines() -> Lines {
    let lines = Lines()
    lines.append("one")
    lines.append(", two")
    return lines
}
