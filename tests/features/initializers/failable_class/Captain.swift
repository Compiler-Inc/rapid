final class Captain: Member {
    let team: String
    var wins: Int?

    init?(name: String, age: Int, team: String) {
        guard team.count > 2 else { return nil }
        self.team = team
        super.init(name: name, age: age)
        wins = age * 2
        if age < 18 { return nil }
    }

    override func badge() -> String { "\(super.badge()) of \(team) \(wins ?? -1)" }
}

func roster(_ lines: [String]) -> [String] {
    var result: [String] = []
    for line in lines {
        if let member = Member(line: line) {
            result.append(member.badge())
        } else {
            result.append("rejected")
        }
    }
    return result
}

func captainBadge(_ name: String, _ age: Int, _ team: String) -> String {
    return Captain(name: name, age: age, team: team)?.badge() ?? "no captain"
}
