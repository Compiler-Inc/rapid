protocol Runner {
    func compute(value: Int) -> Int
}

extension Runner {
    func compute(value: Int = 42) -> Int {
        value + 1
    }
}

struct ConcreteRunner: Runner {
    func compute(value: Int) -> Int {
        value + 100
    }
}

func run() {
    let boxed: any Runner = ConcreteRunner()
    let concrete = ConcreteRunner()
    print(boxed.compute())
    print(boxed.compute(value: 5))
    print(concrete.compute())
    print(concrete.compute(value: 5))
}
