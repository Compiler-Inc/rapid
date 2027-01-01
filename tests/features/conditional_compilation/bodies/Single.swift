struct Info {
    var count: Int {
        #if os(macOS)
        10
        #else
        20
        #endif
    }
    var isMac: Bool {
        #if os(macOS)
        return true
        #else
        return false
        #endif
    }
    static var name: String {
        #if DEBUG
        "debug"
        #elseif os(macOS)
        "mac"
        #else
        "phone"
        #endif
    }
    func f(_ x: Int) -> Int {
        #if swift(>=5.9)
        if x > 1 { 1 } else { 2 }
        #else
        3
        #endif
    }
    var opt: String? {
        #if os(Linux)
        nil
        #else
        "o"
        #endif
    }
}
let picked: Int = {
    #if arch(arm64)
    64
    #else
    32
    #endif
}()
