import Foundation

struct HasURL { var u: URL; var n: Int; var s: String }
struct Dated { var small: Int8 = 1; var at: Date; var more: Int16 = 2; var id: UUID; var last: Bool = true }
struct JustDate { let d: Date }
struct Nested { var h: HasURL; var i: Int; var d: Dated? }
struct ManyDates { var list: [Date]; var by: [String: URL]; var one: Date?; weak var w: Leaving? }
struct Around2<T> { var u: URL; var t: T }
enum MayURL { case a(URL), b(Int), c, d(Date, String) }
enum OneURL { case a(URL), none, other }
enum OneDate { case at(Date), never, always }
enum ManyStates { case nested(MayURL), dated(Dated), text(String), nothing }
private struct Hidden { var u: URL?; var b: Bool }
struct Out { enum In { case a(Date); case b(Int8) } ; struct More { var x: In; var y: OneURL } }

func library() {
    let u = URL(string: "https://example.com/a")!, w = URL(string: "file:///tmp/x")!, d = Date(timeIntervalSince1970: 0)
    let e = Date(timeIntervalSince1970: 1e9), id = UUID(uuidString: "00000000-0000-0000-0000-000000000001")!
    work([HasURL(u: u, n: 1, s: "s"), HasURL(u: w, n: 2, s: "a string that needs a buffer")])
    work([Dated(at: d, id: id), Dated(small: 3, at: e, more: 4, id: id, last: false)])
    work([JustDate(d: d), JustDate(d: e)])
    work([Nested(h: HasURL(u: u, n: 1, s: "s"), i: 2, d: nil), Nested(h: HasURL(u: w, n: 1, s: "t"), i: 3, d: Dated(at: d, id: id))])
    let held = Leaving(20)
    withExtendedLifetime(held) { work([ManyDates(list: [d, e], by: ["u": u], one: nil, w: held), ManyDates(list: [], by: [:], one: e)]) }
    work([Around2(u: u, t: 1), Around2(u: w, t: 2)]); work([Around2(u: u, t: d)])
    work([MayURL.a(u), .b(7), .c, .d(d, "text"), .a(w)])
    work([OneURL.a(u), .none, .other, .a(w)])
    work([OneDate.at(d), .never, .always, .at(e)])
    work([ManyStates.nested(.a(u)), .nested(.c), .dated(Dated(at: e, id: id)), .text("text"), .nothing])
    let hidden = [Hidden(u: u, b: true), Hidden(u: nil, b: false)]; print("\(hidden[0]) \(hidden[1])", hidden.map { $0.u }, MemoryLayout<Hidden?>.size)
    work([Out.More(x: .a(d), y: .none), Out.More(x: .b(3), y: .a(u))]); work([Out.In.a(e), .b(-1)])
}
