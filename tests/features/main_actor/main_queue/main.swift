import Foundation

let panel = Panel(name: "panel")
panel.later(1)
RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.1))
OnMain.run { panel.show(100) }
let done = DispatchSemaphore(value: 0)
DispatchQueue.global().async {
    OnMain.run { panel.show(1000) }
    done.signal()
}
done.wait()
RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.1))
