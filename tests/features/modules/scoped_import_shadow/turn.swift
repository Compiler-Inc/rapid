import enum Alpha.Tag
import Beta

struct Turn {
    let tag: Tag

    static func append(to items: inout [Packet], _ extra: [Packet]) {
        items += extra
    }

    func make(id: String, text: String) -> [Packet] {
        var out = [Packet(id: id, text: text)]
        out += extra(id: id)
        return out
    }

    func extra(id: String) -> [Packet] {
        [Packet(id: "\(id)-next", text: "more")]
    }
}
