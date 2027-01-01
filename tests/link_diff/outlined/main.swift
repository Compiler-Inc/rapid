// Copy, assign and destroy through the witnesses: the values live in arrays, boxes and generic code.
func churn<T>(_ make: (Int) -> T, _ show: (T) -> String) {
    var all: [T] = []
    for i in 0..<20 { all.append(make(i)) }
    var other = all
    other[3] = all[4]
    all.removeFirst(5)
    all.insert(other[1], at: 2)
    other.swapAt(0, 19)
    let boxed: [Any] = all.map { $0 as Any }
    print(show(other[3]), show(all[2]), show(other[0]), boxed.count, show(boxed[7] as! T))
}

let long = String(repeating: "word", count: 10)
churn({ Row(tags: Array(0...$0), name: long + String($0), owner: $0 % 3 == 0 ? nil : Owner(id: $0)) },
      { "\($0.tags.count) \($0.name) \($0.owner?.id ?? -1)" })
churn({ Lists(words: [long, String($0)], count: $0, title: $0 % 2 == 0 ? nil : long + String($0)) },
      { "\($0.words.joined(separator: ",")) \($0.count) \($0.title ?? "none")" })
