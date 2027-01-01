enum Role {
    case owner, editor, viewer, banned
}

struct Rights {
    var delete = false
    var write = false
    var read = false
    var score: Int16 = -1
}

func rights(for role: Role) -> Rights {
    var rights = Rights()
    switch role {
    case .owner:
        rights.delete = true
        rights.score += 100
        fallthrough
    case .editor:
        rights.write = true
        rights.score += 20
        fallthrough
    case .viewer:
        rights.read = true
        rights.score += 3
    case .banned:
        break
    }
    return rights
}

func stepCount(_ role: Role) -> Int {
    return remainingSteps(from: rights(for: role).write ? 1 : 4).count
}
