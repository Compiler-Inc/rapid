let poem = """
    First line
      indented "quoted" line

    joined \
    together
    tab\tand backslash \\
    """

func letter(to name: String, _ amount: Int) -> String {
    return """
        Dear \(name),
        you owe \(amount) coins\(amount > 100 ? "!" : ".")
        \("nested \(amount * 2)")

        """
}
