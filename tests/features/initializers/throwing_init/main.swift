print(attempt("soup", 6, 180.5))
print(attempt("", 6, 180.5))
print(attempt("stew", 25, 180.5))
print(attempt("bread", 2, 300.25))
let pie = try? Recipe(title: "pie", servings: 8)
print(pie?.title ?? "nothing", pie?.servings ?? -1)
print((try? Recipe(title: "pie", servings: 80)) == nil)
do {
    let oven = try Oven(model: "camp", degrees: -10)
    print(oven.model, oven.degrees)
    _ = try Oven(model: "forge", degrees: 1200)
    print("not reached")
} catch {
    print("caught \(error)")
}
