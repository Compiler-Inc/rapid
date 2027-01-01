@testable import Lib

func waiting() async {
    let vault = Vault()
    await vault.put(3)
    let title = await MainActor.run { let screen = Screen(); screen.show("on"); return screen.title }
    print(await vault.take(), await later(1), title)
}
