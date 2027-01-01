for stage in 1...5 {
    print(stage, remainingSteps(from: stage))
}
print(describeNumber(7))
print(describeNumber(8))
print(describeNumber(-12))
for role in [Role.owner, .editor, .viewer, .banned] {
    let r = rights(for: role)
    print(r.delete, r.write, r.read, r.score, stepCount(role))
}
