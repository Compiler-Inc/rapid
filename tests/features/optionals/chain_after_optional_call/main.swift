import AppKit
let r = R(f: { R(n: $0) }, m: { $0 > 0 ? R(n: $0) : nil }), q = R()
print(b(r) as Any, b(q) as Any, c(r) as Any, d(r), d(q), e(r), h(r.f), h(nil), i(r), i(q), i(R(m: { R(n: $0) })), j(r) != nil, j(q) == nil)
let x = Box(); x.t = Box(); k { x }; k(nil); print(x.v, x.t!.v, l { x } as Any, l(nil) as Any, await m { x } as Any)
final class Del: NSObject, NSTableViewDelegate { func tableView(_ t: NSTableView, heightOfRow r: Int) -> CGFloat { 3.6 } }
final class Non: NSObject, NSTableViewDelegate {}
let t = NSTextView(frame: .zero); t.string = "four"
print(a(NSURL(fileURLWithPath: "/tmp"), .general) as Any, a2(t) as Any, a3(Del(), NSTableView()) as Any, a3(Non(), NSTableView()) as Any)
