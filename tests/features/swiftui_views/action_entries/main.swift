import SwiftUI

struct Refused: Error {}

var values = EnvironmentValues()
values.open(.first)
values.close()
values.cover(true)
print(values.token == nil, values.editor == nil)
values.open = OpenAction { print("open", $0) }
values.close = CloseAction { print("close") }
values.cover = CoverAction { print("cover", $0) }
values.open(.second(name: "n"))
values.close()
values.cover(true)
values.token = TokenAction(isOffered: { true }, request: { nonce in
    if nonce.isEmpty { throw Refused() }
    return nonce == "none" ? nil : nonce + "!"
})
values.editor = EditorAction { AnyView(Text(verbatim: "\(String(describing: $0))")) }
if let token = values.token {
    print(await token.offered())
    for nonce in ["a", "none", ""] {
        do { print(try await token(nonce: nonce) as Any) } catch { print("error", error) }
    }
}
if let editor = values.editor { print(type(of: editor(nil)), type(of: editor(.first))) }
print(type(of: Text(verbatim: "x").covers(true)) == type(of: Text(verbatim: "y").covers(false)))
