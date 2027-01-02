@inline(never)
func dispatch(_ ops: [Int]) -> Int {
    var stack = [Int](repeating: 0, count: 16)
    var locals = [Int](repeating: 0, count: 8)
    var sp = 0
    var ip = 0
    while true {
        let op = ops[ip]
        let arg = ops[ip &+ 1]
        ip &+= 2
        switch op {
        case 0: return sp > 0 ? stack[sp &- 1] : locals[3]
        case 1: stack[sp] = arg; sp &+= 1
        case 2: sp &-= 1; stack[sp &- 1] = stack[sp &- 1] &+ stack[sp]
        case 3: sp &-= 1; stack[sp &- 1] = stack[sp &- 1] &- stack[sp]
        case 4: sp &-= 1; stack[sp &- 1] = stack[sp &- 1] &* stack[sp]
        case 5: sp &-= 1; stack[sp &- 1] = stack[sp &- 1] ^ stack[sp]
        case 6: sp &-= 1; stack[sp &- 1] = stack[sp &- 1] &<< (stack[sp] & 31)
        case 7: sp &-= 1; stack[sp &- 1] = stack[sp &- 1] &>> (stack[sp] & 31)
        case 8: stack[sp &- 1] = 0 &- stack[sp &- 1]
        case 9: stack[sp &- 1] = ~stack[sp &- 1]
        case 10: stack[sp] = locals[arg]; sp &+= 1
        case 11: sp &-= 1; locals[arg] = stack[sp]
        case 12: ip = arg
        case 13: sp &-= 1; if stack[sp] == 0 { ip = arg }
        case 14: sp &-= 1; if stack[sp] != 0 { ip = arg }
        case 15: stack[sp &- 1] &+= 1
        case 16: stack[sp &- 1] &-= 1
        default: return -1
        }
    }
}

print(dispatch([1, 5, 11, 1, 10, 1, 0, 0]))
