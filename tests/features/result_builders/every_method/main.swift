for (n, size) in [(0, Size.small), (1, .large(4)), (2, .large(10)), (3, .odd)] { print(lines(n, size)) }
let on = true
let text = Text { "k"; if on { 4 } }
print(text.parts, text.header, Text { }.parts)
