struct `class` { var `init`: Int; var größe = 1; static func + (a: `class`, b: `class`) -> `class` { a } }
let 数 = `class`(`init`: 3)
let text = """
    a "quoted" \("in" + "\("deep")") {
      b \
    c
    """
let `let` = 数.`init` + 数.größe
print((数 + 数).`init`, text, `let`)
