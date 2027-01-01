import Foundation

for number in -2...2 {
    if let order = order(number) {
        print(number, word(for: order), self_number(order))
    } else {
        print(number, "is no order")
    }
}

func self_number(_ order: ComparisonResult) -> Int { number(of: order) }

for number: UInt in [0, 1, 2, 3, 4, 5, 77] {
    guard let style = style(number) else {
        print(number, "is no style")
        continue
    }
    print(number, word(for: style), number_of(style), isFull(style))
}

func number_of(_ style: DateFormatter.Style) -> UInt { number(of: style) }

print(options(65).rawValue, first([]).rawValue, first([1]).rawValue)
print(text(of: .doorOpened), text(of: .doorClosed))
print(text(of: name("a name")), text(of: longer(.doorOpened)))
