var list = List()
list.append(3)
list.append(contentsOf: [1, 2, 9, 4])
list.sort()
list[1] += 10
print(Array(list), list.count, list.reversed().first!)
list.swapAt(0, 2)
list.removeAll { $0 == 1 }
change(&list, at: 0) { $0 *= 2 }
print(Array(list))
changeRange(&list, 1..<3) { $0[1] = 70; $0.reverse() }
print(Array(list))
do { try failing(&list, 0..<2) { $0[0] = 555; throw Stop() } } catch { print("stopped", Array(list)) }
print(numbers())
