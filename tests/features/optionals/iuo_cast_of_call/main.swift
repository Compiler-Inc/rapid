import Foundation

struct Names {
    subscript(_ index: Int) -> String! {
        if index == 1 { return "first" }
        return nil
    }
}

func read(_ index: Int) -> String! {
    return Names()[index]
}

let name = read(1) as NSString
let entry = Names()[1] as String
let missing = read(0) as String?
print(name, entry, missing == nil)

let issue = CFErrorCreate(nil, "example" as CFString, 7, nil)!
print(CFErrorGetDomain(issue) as String)
