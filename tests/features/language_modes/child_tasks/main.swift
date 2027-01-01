import Foundation

let done = DispatchSemaphore(value: 0)
Task.detached {
    print(await pair(), await checked(1), await checked(5))
    done.signal()
}
done.wait()
