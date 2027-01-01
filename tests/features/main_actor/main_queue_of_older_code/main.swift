import Foundation

func turn(_ seconds: Double = 0.1) { RunLoop.main.run(until: Date(timeIntervalSinceNow: seconds)) }

let counter = Counter()
counter.later()
turn()
counter.work { say("sum \($0)") }
turn(0.2)
let read = DispatchSemaphore(value: 0)
DispatchQueue.global().async {
    print("read", counter.value())
    read.signal()
}
turn(0.2)
read.wait()
counter.task()
turn()
counter.byAnotherName()
turn(0.2)
counter.done.wait()
let screen = MainActor.assumeIsolated { Screen() }
MainActor.assumeIsolated { screen.add("a") }
screen.addFromAnywhere("b")
turn()
MainActor.assumeIsolated { print(screen.lines) }
