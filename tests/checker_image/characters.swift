import RegexBuilder
let a = CharacterClass("a"..."f", .digit)
let b = CharacterClass("a"..."f")
let c = CharacterClass(.digit)
func f(_ c: CharacterClass...) {}
let d = "a"..."f"
let e: ClosedRange<Character> = "a"..."f"
let g = CharacterClass.anyOf("ab")
func h(_ c: ClosedRange<Character>) -> Int { 1 }
let i = h("a"..."f")
let j = ("a"..."f").contains("b" as Character)
func k(_ c: Character) -> Bool { switch c { case "a"..."f": true; default: false } }
let l = "a" + "b" == "ab"
let m = "a" < "b"
