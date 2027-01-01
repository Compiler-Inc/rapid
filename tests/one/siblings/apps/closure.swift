func run() { let h: Handler = { "\($0)" }; print(h(3)); each([1, 2]) { print($0) } }
