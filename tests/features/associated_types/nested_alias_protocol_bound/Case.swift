extension String {
    init<T: FixedWidthInteger, Encoding: Unicode.Encoding>(
        decodingBytes bytes: [T],
        as encoding: Encoding.Type
    ) {
        self = bytes.withUnsafeBytes { raw in
            String(
                decoding: raw.bindMemory(to: Encoding.CodeUnit.self).lazy.map { $0 },
                as: encoding
            )
        }
    }
}

func codeUnitSize<E: Unicode.Encoding>(_ encoding: E.Type) -> Int {
    MemoryLayout<E.CodeUnit>.size
}
