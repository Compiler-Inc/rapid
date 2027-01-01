import Combine

let net = Net()
let loader = Loader(net), alone = Loader(nil)
let again = loader.reconnects.sink { print("again") }
net.online.send(false)
net.online.send(true)
again.cancel()
let end = alone.reconnects.sink(receiveCompletion: { print($0) }, receiveValue: { print("never") })
let count = loader.count.sink { print($0) }
let other = alone.count.sink(receiveCompletion: { print($0) }, receiveValue: { print($0) })
let one = loader.load(3).sink(receiveCompletion: { print($0) }, receiveValue: { print($0 as Any) })
let bad = loader.load(-1).sink(receiveCompletion: { print($0) }, receiveValue: { print($0 as Any) })
let none = loader.none.sink { print($0) }, maybe = loader.maybe.sink { print($0 as Any) }
_ = (end, count, other, one, bad, none, maybe)
