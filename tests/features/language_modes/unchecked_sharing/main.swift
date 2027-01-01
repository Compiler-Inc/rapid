import Foundation

print(remember("b"), remember("c"), Registry.limit)
let done = DispatchSemaphore(value: 0)
Task.detached {
    print(await collect())
    done.signal()
}
done.wait()
