import First
import Second
import Umbrella

func uses() {
    print(First.hello(), Second.hello(), Umbrella.hello(), Umbrella.onlyHere())
    print(First.measure(4), Second.measure(4), Second.measure(4, by: 10))
    print(First.wrap("a"), Second.wrap("a"))
    print(First.version, Second.version, Umbrella.version)
    First.counter += 1
    Second.counter += 2
    print(First.counter, Second.counter)
    let picked: [() -> String] = [First.hello, Second.hello]
    print(picked.map { $0() })
    print(First.Label("x").text, Second.Label("x").text)
}
