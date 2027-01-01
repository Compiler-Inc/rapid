protocol ByteSink: AnyObject, TextOutputStream {
    func write(_ bytes: [UInt8])
}

extension ByteSink {
    func write(_ string: String) {
        write(Array(string.utf8))
    }
}

final class MemorySink: ByteSink {
    var data: [UInt8] = []
    func write(_ bytes: [UInt8]) {
        data.append(contentsOf: bytes)
    }
}

protocol BaseWriter {
    mutating func push(_ text: String)
}

protocol ObjectWriter: AnyObject, BaseWriter {
    var log: [String] { get set }
}

extension ObjectWriter {
    func push(_ text: String) {
        log.append(text)
    }
}

final class ListWriter: ObjectWriter {
    var log: [String] = []
}

func emitExistential(_ sink: ByteSink) {
    sink.write("hi")
    sink.write([33])
}

func emitGeneric<S: ByteSink>(_ sink: S) {
    sink.write("ok")
}

func emitObjectWriter(_ writer: ObjectWriter) {
    writer.push("one")
}

func emitObjectWriterGen<W: ObjectWriter>(_ writer: W) {
    writer.push("two")
}
