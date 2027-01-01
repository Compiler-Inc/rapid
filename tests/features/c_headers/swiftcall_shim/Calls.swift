func bumpBy(_ value: inout Int32, _ n: UInt32) {
    withUnsafeMutablePointer(to: &value) { ptr in
        shim_bump_n(UnsafeMutableRawPointer(ptr), n)
    }
}

func addViaShim(_ a: Int32, _ b: Int32) -> Int32 {
    shim_add_pair(a, b)
}
