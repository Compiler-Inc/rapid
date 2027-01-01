import Foundation

func packed(_ first: UInt8, _ last: UInt8) -> uuid_t {
    uuid_t(first, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, last)
}

let bytes = packed(13, 29)
print(bytes.0, bytes.15)
