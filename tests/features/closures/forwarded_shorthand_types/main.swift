func forward<F>(_ item: F, with body: (F) -> Int) -> Int { body(item) }
func consume(_ process: (Int, String) -> Int) -> Int { process(2, "abc") }
let result = forward({ $0 + $1.count }, with: { action in consume(action) })
print(result)
