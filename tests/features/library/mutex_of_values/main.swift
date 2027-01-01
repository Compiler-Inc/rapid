import Synchronization
let b = Box(2)
print(b.add("ab"), b.add("c"), b.count.withLock { $0 }, b.names.withLock { $0 }, b.tries() as Any)
let k = Kept("x")
print(k.take() as Any, k.take() as Any)
