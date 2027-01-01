import Combine
import Foundation

let numbers = CurrentValueSubject<Int, Never>(0)
var got: [Int] = []
let kept = numbers.latestPerTurn().sink { got.append($0) }
numbers.send(1)
numbers.send(2)
for _ in 0..<5 { await Task.yield() }
await withCheckedContinuation { c in DispatchQueue.main.async { c.resume() } }
print(got)
numbers.send(3)
numbers.send(4)
await withCheckedContinuation { c in DispatchQueue.main.async { c.resume() } }
print(got)
kept.cancel()
numbers.send(5)
await withCheckedContinuation { c in DispatchQueue.main.async { c.resume() } }
print(got)
