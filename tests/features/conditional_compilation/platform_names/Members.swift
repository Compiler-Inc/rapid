#if os(anyAppleOS)
struct Host { let name = "apple" }
#else
struct Host { let name = 0 }
#endif

struct Worker {
    #if _runtime(_multithreaded)
    let count = 4
    #else
    let count = "one"
    #endif

    func doubled() -> [Int] {
        [1, 2, count]
        #if os(anyAppleOS)
            .map { $0 * 2 }
        #endif
    }
}
