import Foundation

func show(_ page: Page?) {
    guard let page else { return print("nothing") }
    print(page, page.id == page, Set([page, page.id, .home]).count)
}

for text in ["a/b/key", "a/talk", "a/hello", "a/account", "a/credits", "a/rest", "a/12", "a/b/averylongword"] {
    show(Page(opened: URL(string: text)!))
}
show(Page(Taken(opens: .history(EntryKey(text: "h")), name: "n")))
show(Page(Taken(opens: .report(Report(id: 4)), name: "n")))
show(Page(Taken(opens: nil, name: "n")))
for goal in [Goal.page(nil), .page(Report(id: 7)), .shelf(.credits), .shelf(.refund), .shelf(.unknown), .kinds(.credits), .kinds(.account), .unknown] {
    show(Page(goal))
}
show(.item(Item(id: 1), next: .goBack))
show(.item(Item(id: 1), image: URL(string: "x:y")))
show(.talk(.message("m", query: "q", found: .thought)))
print(Page.item(Item(id: 1)) == .item(Item(id: 1), image: nil, next: .openList), Page.item(Item(id: 1)) == .item(Item(id: 1), next: .goBack))
print([Planned.refund, .connect(provider: "P"), .credits].map { $0.title + "|" + $0.gap })
print(Setting.allCases, Found(rawValue: "thought") as Any, Found(rawValue: "x") as Any, Found.text.rawValue)
