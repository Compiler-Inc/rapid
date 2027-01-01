enum lib {
    enum sub {
        @propertyWrapper struct Twice {
            private var value: Int
            init(wrappedValue: Int) { value = wrappedValue }
            var wrappedValue: Int { get { value * 2 } set { value = newValue } }
        }
    }
}

struct Two { @lib.sub.Twice var x = 4 }

func wrappers() {
    var two = Two()
    print(two.x)
    two.x = 5
    print(two.x)
}
