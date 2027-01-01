enum Skill: String, CaseIterable {
    case paint, weld, drive, cook
}

struct Worker {
    let name: String
    let skills: Set<Skill>
}

func shared(_ a: Worker, _ b: Worker) -> Set<Skill> {
    return a.skills.intersection(b.skills)
}

func together(_ workers: [Worker]) -> Set<Skill> {
    var all: Set<Skill> = []
    for worker in workers {
        all.formUnion(worker.skills)
    }
    return all
}

func sortedNames(_ skills: Set<Skill>) -> [String] {
    return skills.map { $0.rawValue }.sorted()
}
