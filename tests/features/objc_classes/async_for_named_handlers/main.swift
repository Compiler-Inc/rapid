import WebKit

let yes = Guide(answer: .allow), no = Guide(answer: .cancel)
print(await policy(of: yes), await policy(of: no), yes.asked, no.asked)
print(await tile(1, 2), await tile(2, 1), await tile(3, 9))
