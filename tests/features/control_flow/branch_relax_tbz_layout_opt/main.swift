// Regression: branch relaxation emits an unregistered `tbz/tbnz +8; b L_true`
// skip trampoline when a target exceeds +-32KB; hot/cold layout can then move
// L_true after `b L_true` and replace `b` with `nop`, collapsing both arms.
@inline(never)
func scan(_ s: String, _ startState: Int) -> Int {
    var st = startState
    var acc = 0
    var i = s.startIndex
    let end = s.endIndex
    outer: while i < end {
        let c = s[i]
        switch st {
        case 0:
            switch c {
            case " ": break
            case ".": acc += 10; st = 1
            default: acc += 100; st = 1
            }
        case 1: switch c { case " ": acc &+= 1; case ".": st = 2; case "!", "@", "#", "$", "%": acc &+= 7; case "a", "b", "c", "d": st = 0; default: acc &+= 3 }
        case 2: switch c { case " ": acc &+= 2; case ".": st = 3; case "!", "@", "#", "$", "%": acc &+= 14; case "a", "b", "c", "d": st = 1; default: acc &+= 6 }
        case 3: switch c { case " ": acc &+= 3; case ".": st = 4; case "!", "@", "#", "$", "%": acc &+= 21; case "a", "b", "c", "d": st = 2; default: acc &+= 9 }
        case 4: switch c { case " ": acc &+= 4; case ".": st = 5; case "!", "@", "#", "$", "%": acc &+= 28; case "a", "b", "c", "d": st = 3; default: acc &+= 12 }
        case 5: switch c { case " ": acc &+= 5; case ".": st = 6; case "!", "@", "#", "$", "%": acc &+= 35; case "a", "b", "c", "d": st = 4; default: acc &+= 15 }
        case 6: switch c { case " ": acc &+= 6; case ".": st = 7; case "!", "@", "#", "$", "%": acc &+= 42; case "a", "b", "c", "d": st = 5; default: acc &+= 18 }
        case 7: switch c { case " ": acc &+= 7; case ".": st = 8; case "!", "@", "#", "$", "%": acc &+= 49; case "a", "b", "c", "d": st = 6; default: acc &+= 21 }
        case 8: switch c { case " ": acc &+= 8; case ".": st = 9; case "!", "@", "#", "$", "%": acc &+= 56; case "a", "b", "c", "d": st = 7; default: acc &+= 24 }
        case 9: switch c { case " ": acc &+= 9; case ".": st = 10; case "!", "@", "#", "$", "%": acc &+= 63; case "a", "b", "c", "d": st = 8; default: acc &+= 27 }
        case 10: switch c { case " ": acc &+= 10; case ".": st = 11; case "!", "@", "#", "$", "%": acc &+= 70; case "a", "b", "c", "d": st = 9; default: acc &+= 30 }
        case 11: switch c { case " ": acc &+= 11; case ".": st = 12; case "!", "@", "#", "$", "%": acc &+= 77; case "a", "b", "c", "d": st = 10; default: acc &+= 33 }
        case 12: switch c { case " ": acc &+= 12; case ".": st = 13; case "!", "@", "#", "$", "%": acc &+= 84; case "a", "b", "c", "d": st = 11; default: acc &+= 36 }
        case 13: switch c { case " ": acc &+= 13; case ".": st = 14; case "!", "@", "#", "$", "%": acc &+= 91; case "a", "b", "c", "d": st = 12; default: acc &+= 39 }
        case 14: switch c { case " ": acc &+= 14; case ".": st = 15; case "!", "@", "#", "$", "%": acc &+= 98; case "a", "b", "c", "d": st = 13; default: acc &+= 42 }
        case 15: switch c { case " ": acc &+= 15; case ".": st = 16; case "!", "@", "#", "$", "%": acc &+= 105; case "a", "b", "c", "d": st = 14; default: acc &+= 45 }
        case 16: switch c { case " ": acc &+= 16; case ".": st = 17; case "!", "@", "#", "$", "%": acc &+= 112; case "a", "b", "c", "d": st = 15; default: acc &+= 48 }
        case 17: switch c { case " ": acc &+= 17; case ".": st = 18; case "!", "@", "#", "$", "%": acc &+= 119; case "a", "b", "c", "d": st = 16; default: acc &+= 51 }
        case 18: switch c { case " ": acc &+= 18; case ".": st = 19; case "!", "@", "#", "$", "%": acc &+= 126; case "a", "b", "c", "d": st = 17; default: acc &+= 54 }
        case 19: switch c { case " ": acc &+= 19; case ".": st = 20; case "!", "@", "#", "$", "%": acc &+= 133; case "a", "b", "c", "d": st = 18; default: acc &+= 57 }
        case 20: switch c { case " ": acc &+= 20; case ".": st = 21; case "!", "@", "#", "$", "%": acc &+= 140; case "a", "b", "c", "d": st = 19; default: acc &+= 60 }
        case 21: switch c { case " ": acc &+= 21; case ".": st = 22; case "!", "@", "#", "$", "%": acc &+= 147; case "a", "b", "c", "d": st = 20; default: acc &+= 63 }
        case 22: switch c { case " ": acc &+= 22; case ".": st = 23; case "!", "@", "#", "$", "%": acc &+= 154; case "a", "b", "c", "d": st = 21; default: acc &+= 66 }
        case 23: switch c { case " ": acc &+= 23; case ".": st = 24; case "!", "@", "#", "$", "%": acc &+= 161; case "a", "b", "c", "d": st = 22; default: acc &+= 69 }
        case 24: switch c { case " ": acc &+= 24; case ".": st = 25; case "!", "@", "#", "$", "%": acc &+= 168; case "a", "b", "c", "d": st = 23; default: acc &+= 72 }
        case 25: switch c { case " ": acc &+= 25; case ".": st = 26; case "!", "@", "#", "$", "%": acc &+= 175; case "a", "b", "c", "d": st = 24; default: acc &+= 75 }
        case 26: switch c { case " ": acc &+= 26; case ".": st = 27; case "!", "@", "#", "$", "%": acc &+= 182; case "a", "b", "c", "d": st = 25; default: acc &+= 78 }
        case 27: switch c { case " ": acc &+= 27; case ".": st = 28; case "!", "@", "#", "$", "%": acc &+= 189; case "a", "b", "c", "d": st = 26; default: acc &+= 81 }
        case 28: switch c { case " ": acc &+= 28; case ".": st = 0; case "!", "@", "#", "$", "%": acc &+= 196; case "a", "b", "c", "d": st = 27; default: acc &+= 84 }
        default: break outer
        }
        i = s.index(after: i)
    }
    return acc
}

print(scan("a", 0))
print(scan(".", 0))
print(scan(" ", 0))
