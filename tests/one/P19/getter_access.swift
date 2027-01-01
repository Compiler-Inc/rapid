struct Token {}
protocol Source {
    var current: Token { get set }
    var next: Token { mutating get set }
}

struct Provider: Source {
    var current = Token()
    var next: Token {
        mutating get {
            current = read()
            return current
        }
        set { current = newValue }
    }
}

nonisolated(unsafe) var item: any Source = Provider()

func read() -> Token { item.current }

// This getter reenters read() while the exclusive access is live.
func advance() -> Token { item.next }
