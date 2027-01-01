var list = ChoreList(today: 100, chores: [
    Chore(id: 3, title: "water the plants", repeats: .every(days: 4), due: 98, steps: [.init(title: "fill can")]),
    Chore(id: -8, title: "taxes", due: 90, steps: [.init(title: "find papers", done: true), .init(title: "send")]),
])
print(overdue(list), list[-8]?.progress ?? -1, list[3]?.progress ?? -1)
list.finish(3)
list.finish(-8)
list.finish(55)
print(list[3]?.due ?? 0, list[3]?.isDone ?? true, list[-8]?.isDone ?? false)
print(overdue(list))
list.today = 110
list.today += 1
print(overdue(list), list.history)
list[-8] = nil
list[20] = Chore(id: 20, title: "paint")
list[20]?.steps.append(.init(title: "buy brush"))
list[20]?.isDone = true
print(list.chores.count, list[20]?.progress ?? -1, list[-8] == nil)
