/* A C struct with a trailing fixed-size array that Swift drops still keeps its C size, alignment, and opaque tail. */
import Darwin

struct ThreadHolder {
    var handle: pthread_t?
    var storage: _opaque_pthread_t?
}

extension _opaque_pthread_t {
    var signature: Int { __sig }
}

func checkOpaqueLayouts() -> [Int] {
    [
        MemoryLayout<pthread_t>.size,
        MemoryLayout<pthread_t?>.size,
        MemoryLayout<_opaque_pthread_t>.size,
        MemoryLayout<_opaque_pthread_t>.alignment,
        MemoryLayout<_opaque_pthread_t?>.size,
        MemoryLayout<_opaque_pthread_t?>.stride,
        MemoryLayout<ThreadHolder>.size,
    ]
}
