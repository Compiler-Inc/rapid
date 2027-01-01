extension Root.Mid {
    struct Leaf {
        var value: Int
    }
}

typealias RootAlias = Root
typealias MidLeafAlias = Root.Mid.Leaf
typealias BoxAlias<U> = Box<U>
typealias Metric = Metered
