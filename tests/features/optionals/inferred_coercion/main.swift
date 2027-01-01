func render(_ text: String) -> String {
    "value=\(text as Optional)"
}
print(render("abc"))
