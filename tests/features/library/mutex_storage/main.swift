import Synchronization

let ledger = Ledger()
print(ledger.bump(), ledger.bump(), ledger.label)
ledger.add("tea", 3)
ledger.add("milk", 4)
print(ledger.summary(), ledger.flip(), ledger.flip())

let watcher = Watcher()
print(watcher.read())
watcher.set(12)
print(watcher.read(), watcher.after)

do {
    let keeper = Keeper(Token("one"))
    keeper.swap(Token("two"))
    print("swapped")
    keeper.swap(nil)
    keeper.swap(Token("three"))
}

shared.withLock { $0.append(contentsOf: [4, 5]) }
print(shared.withLock { $0.count })
hits.add(2, ordering: .relaxed)
print(hits.load(ordering: .relaxed))
print(MemoryLayout<Mutex<UInt8>>.size, MemoryLayout<Mutex<UInt8>>.stride, MemoryLayout<Mutex<String>>.size)
