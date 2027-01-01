import Foundation

var op = Operation()
updateName(&op, "first")
print(op.name ?? "nil")
updateName(&op, nil)
print(op.name ?? "nil")

var p = Progress(totalUnitCount: 10)
bumpTotal(&p, 5)
print(p.totalUnitCount)

p.localizedDescription = "ok"
do {
    try updateDescThrowing(&p)
} catch {
    print(p.localizedDescription ?? "nil")
}
