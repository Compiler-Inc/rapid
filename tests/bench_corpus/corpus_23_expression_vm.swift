import Darwin

enum Instruction {
    case literal(Int)
    case load(Int)
    case add
    case multiply
    case xor
    case skipEven(Int)
    case jump(Int)
}

indirect enum Expression {
    case literal(Int)
    case variable(Int)
    case sum(Expression, Expression)
    case product(Expression, Expression)
    case xor(Expression, Expression)
    case choose(Expression, Expression, Expression)

    func evaluate(_ locals: [Int]) -> Int {
        switch self {
        case .literal(let n):
            return n
        case .variable(let slot):
            return locals[slot]
        case .sum(let a, let b):
            return a.evaluate(locals) &+ b.evaluate(locals)
        case .product(let a, let b):
            return a.evaluate(locals) &* b.evaluate(locals)
        case .xor(let a, let b):
            return a.evaluate(locals) ^ b.evaluate(locals)
        case .choose(let condition, let yes, let no):
            if condition.evaluate(locals) & 1 == 1 { return yes.evaluate(locals) }
            return no.evaluate(locals)
        }
    }

    func emit(into code: inout [Instruction]) {
        switch self {
        case .literal(let n):
            code.append(.literal(n))
        case .variable(let slot):
            code.append(.load(slot))
        case .sum(let left, let right):
            left.emit(into: &code)
            right.emit(into: &code)
            code.append(.add)
        case .product(let left, let right):
            left.emit(into: &code)
            right.emit(into: &code)
            code.append(.multiply)
        case .xor(let left, let right):
            left.emit(into: &code)
            right.emit(into: &code)
            code.append(.xor)
        case .choose(let condition, let yes, let no):
            condition.emit(into: &code)
            let branch = code.count
            code.append(.skipEven(0))
            yes.emit(into: &code)
            let exit = code.count
            code.append(.jump(0))
            code[branch] = .skipEven(code.count)
            no.emit(into: &code)
            code[exit] = .jump(code.count)
        }
    }
}

struct VirtualMachine {
    var stack: [Int] = []

    mutating func execute(_ code: [Instruction], locals: [Int]) -> Int {
        stack.removeAll(keepingCapacity: true)
        var pc = 0
        while pc < code.count {
            let op = code[pc]
            pc += 1
            switch op {
            case .literal(let value):
                stack.append(value)
            case .load(let slot):
                stack.append(locals[slot])
            case .add:
                let rhs = stack.removeLast()
                let lhs = stack.removeLast()
                stack.append(lhs &+ rhs)
            case .multiply:
                let rhs = stack.removeLast()
                let lhs = stack.removeLast()
                stack.append(lhs &* rhs)
            case .xor:
                let rhs = stack.removeLast()
                let lhs = stack.removeLast()
                stack.append(lhs ^ rhs)
            case .skipEven(let target):
                let condition = stack.removeLast()
                if condition & 1 == 0 { pc = target }
            case .jump(let target):
                pc = target
            }
        }
        precondition(stack.count == 1)
        return stack[0]
    }
}

struct Generator {
    var seed: UInt32 = 101

    mutating func make(depth: Int) -> Expression {
        seed = seed &* 1664525 &+ 1013904223
        let choice = Int(seed >> 16)
        if depth == 0 {
            if choice % 3 == 0 { return .literal(choice % 101 - 50) }
            return .variable(choice % 5)
        }
        let a = make(depth: depth - 1)
        let b = make(depth: depth - 1)
        switch choice % 5 {
        case 0: return .product(a, b)
        case 1: return .xor(a, b)
        case 2: return .choose(.variable(choice % 5), a, b)
        default: return .sum(a, b)
        }
    }
}

@inline(never)
func interpret(_ programs: Int) -> UInt64 {
    var generator = Generator()
    var machine = VirtualMachine()
    var digest: UInt64 = 0
    for n in 0..<programs {
        let tree = generator.make(depth: 5 + n % 3)
        var bytecode: [Instruction] = []
        tree.emit(into: &bytecode)
        for i in 0..<64 {
            let locals = [i, n, i * 11 - 97, i ^ n, i &* n]
            let expected = tree.evaluate(locals)
            let result = machine.execute(bytecode, locals: locals)
            precondition(result == expected)
            digest = digest &* 65599 ^ UInt64(bitPattern: Int64(result))
        }
    }
    return digest
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = interpret(160)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
