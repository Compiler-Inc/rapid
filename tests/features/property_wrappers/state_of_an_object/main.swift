import SwiftUI

@MainActor final class Store { var asked: Int? }

let store = Store()
let made = panel(Binding(get: { store.asked }, set: { store.asked = $0 }))
print(made.title, made.request as Any)
print(made.use(), store.asked as Any)
print(Mirror(reflecting: made).children.count, type(of: made.body))
