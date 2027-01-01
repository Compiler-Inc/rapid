import Combine
import Foundation

func turn() { RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05)) }

let numbers = PassthroughSubject<Int, Never>()
let kept = Latest(upstream: numbers).sink { print("got", $0) }
numbers.send(1)
numbers.send(2)
numbers.send(3)
turn()
numbers.send(4)
turn()
kept.cancel()
numbers.send(5)
turn()

let words = PassthroughSubject<String, Never>()
let first = Latest(upstream: words).first().sink(receiveCompletion: { print("end", $0) }, receiveValue: { print($0) })
words.send("a")
words.send("b")
turn()
words.send("c")
turn()
