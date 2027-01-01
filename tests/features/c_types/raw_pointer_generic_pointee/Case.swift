import Dispatch

protocol Sink {
    associatedtype OutputType
    func output(from buffer: UnsafeRawBufferPointer) throws -> OutputType
}

extension Sink {
    func output(from data: DispatchData) throws -> OutputType {
        try data.withUnsafeBytes { ptr in
            let buffer = UnsafeRawBufferPointer(start: ptr, count: data.count)
            return try self.output(from: buffer)
        }
    }
}

struct ByteCountSink: Sink {
    func output(from buffer: UnsafeRawBufferPointer) throws -> Int {
        buffer.count
    }
}
