import Combine

struct Broken: Error {}

/// A subject serves its subscribers in no fixed order, so each one gets a subject of its own.
func run(_ name: String, _ subscribe: (PassthroughSubject<Int, Never>) -> AnyCancellable) {
    print(name)
    let numbers = PassthroughSubject<Int, Never>()
    let kept = subscribe(numbers)
    for n in 1...8 { numbers.send(n) }
    kept.cancel()
    numbers.send(9)
}

run("second") { $0.everySecond().sink { print($0) } }
run("fourth") { $0.everyFourth().sink { print($0) } }
run("ticks") { $0.ticks().sink { print($0) } }
run("described") { $0.described().sink { print($0) } }

let words = PassthroughSubject<String, Broken>()
let kept = words.paired().sink(
    receiveCompletion: { print("end", $0) },
    receiveValue: { print($0.0 + $0.1) }
)
words.send("ab")
words.send(completion: .failure(Broken()))
kept.cancel()
print(Output().name)
