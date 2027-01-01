import Foundation
import FieldTypes

struct Required<T: Codable>: Codable {
    let value: T
}

func check() throws {
    struct Row: Codable {
        typealias Code = Cell<Row, String?>
        typealias Note = String?
        typealias Detail = Note
        let code: Code
        let note: Detail
        let count: Maybe<Int>
        let name: Same<String?>
    }

    let encoder = JSONEncoder()
    let decoder = JSONDecoder()
    let missing = Data("{}".utf8)
    let data = try encoder.encode(Row(code: Cell(nil), note: nil, count: nil, name: nil))
    print(String(decoding: data, as: UTF8.self))
    let row = try decoder.decode(Row.self, from: data)
    print(row.code.value == nil, row.note == nil, row.count == nil, row.name == nil)
    print((try? decoder.decode(Row.self, from: missing)) == nil)

    let text = #"{"code":"a","note":"b","count":3,"name":"d"}"#
    let full = try decoder.decode(Row.self, from: Data(text.utf8))
    print(full.code.value ?? "-", full.note ?? "-", full.count ?? 0, full.name ?? "-")

    let generic = try encoder.encode(Required<String?>(value: nil))
    print(String(decoding: generic, as: UTF8.self))
    print((try? decoder.decode(Required<String?>.self, from: missing)) == nil)
}

try check()
