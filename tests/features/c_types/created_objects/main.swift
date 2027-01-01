import Dispatch

print(groupIsGone(), semaphoreIsGone(0), semaphoreIsGone(3))
let gate = Gate()
gate.pass(4)
print(gate.passed, shared())
weak var gone: DispatchSemaphore?
do {
    let other = Gate()
    gone = other.semaphore
    other.pass(1)
}
print(gone == nil)
