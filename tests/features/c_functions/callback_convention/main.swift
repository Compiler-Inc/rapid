import Darwin

setvbuf(stdout, nil, _IONBF, 0)

var thread: pthread_t?
let input = Box()
input.value = 1
let rc = pthread_create(&thread, nil, worker, Unmanaged.passRetained(input).toOpaque())
var out: UnsafeMutableRawPointer?
let jrc = pthread_join(thread!, &out)
let result = Unmanaged<Box>.fromOpaque(out!).takeRetainedValue()
print("thread", rc, jrc, result.value)

var nums: [Int32] = [30, 10, 20, 5]
nums.withUnsafeMutableBufferPointer { buf in
    qsort(buf.baseAddress, buf.count, MemoryLayout<Int32>.stride) { a, b in
        let av = a!.load(as: Int32.self)
        let bv = b!.load(as: Int32.self)
        return av < bv ? -1 : av > bv ? 1 : 0
    }
}
print("sorted", nums)

let prev = signal(SIGUSR1, handleSignal)
let restored = signal(SIGUSR1, prev)
print("signal", prev == nil, restored != nil)

print("atexit_rc", atexit(onExit))
