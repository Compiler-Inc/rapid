func counted() -> Made {
    Made {
        struct Outer {
            var all = numbers()
            struct Inner { var twice = numbers().count * 2 }
            var inner = Inner()
            lazy var last = numbers()
        }
        var outer = Outer()
        return outer.all.count + outer.inner.twice + outer.last[1]
    }
}

func wrapped() -> Made {
    Made {
        struct Box {
            @Doubled var size = 21
            var name: String { "\(size) \($size)" }
        }
        return Box().name
    }
}

/// The builder is a type of the body too.
func built() -> Made {
    Made {
        @resultBuilder struct Last<Content> {
            static func buildBlock(_ content: Content) -> Content { content }
        }
        func make<Content>(@Last<Content> _ body: () -> Content) -> Content { body() }
        return make {
            let start = 3
            start + 1
        }
    }
}
