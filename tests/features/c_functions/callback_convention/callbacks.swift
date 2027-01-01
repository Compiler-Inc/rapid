import Darwin

final class Box {
    var value: Int = 0
}

func worker(_ raw: UnsafeMutableRawPointer) -> UnsafeMutableRawPointer? {
    let box = Unmanaged<Box>.fromOpaque(raw).takeRetainedValue()
    box.value += 41
    return Unmanaged.passRetained(box).toOpaque()
}

func handleSignal(_ sig: Int32) {}

func onExit() {
    print("atexit")
}
