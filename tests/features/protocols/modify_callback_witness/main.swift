func run(_ step: Int) {
    var filter = Filter(content: { $0 - step })
    print(filter.content!(6))
    update(&filter) { fn in
        let old = fn!
        fn = { old($0) * step }
    }
    print(filter.content!(6))
    update(&filter) { fn in
        fn = { $0 + 2 * step }
        throw Stop.here
    }
    print(filter.content!(6))
    update(&filter) { $0 = nil }
    print(filter.content == nil)
}
run(3)
