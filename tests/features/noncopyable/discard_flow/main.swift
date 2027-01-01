EmptyToken().alwaysDiscard()
EmptyToken().branchConsume(drop: true)
EmptyToken().branchConsume(drop: false)
EmptyToken().earlyExit(drop: true)
EmptyToken().earlyExit(drop: false)
EmptyToken().switchBranch(mode: 0)
EmptyToken().switchBranch(mode: 1)

Counter(id: 1).branchConsume(drop: true)
Counter(id: 2).branchConsume(drop: false)
Counter(id: 3).branchCall(drop: true)
Counter(id: 4).branchCall(drop: false)
_ = Counter(id: 5).branchReturn(drop: true)
_ = Counter(id: 6).branchReturn(drop: false)
Counter(id: 7).branchNested(a: true, b: true)
Counter(id: 8).branchNested(a: true, b: false)
Counter(id: 9).branchNested(a: false, b: false)
do {
    try Counter(id: 10).branchThrow(drop: true)
} catch {
    print("caught 10")
}
do {
    try Counter(id: 11).branchThrow(drop: false)
} catch {
    print("caught 11")
}
Counter(id: 12).bothDiscard(drop: true)
Counter(id: 13).bothDiscard(drop: false)
