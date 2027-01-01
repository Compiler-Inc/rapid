import Foundation

let vault = Vault()
for code in ["1234", "", "9", "fault", "legacy"] {
    print(attempt(vault, code))
}
print(attempt(Vault(lockedMinutes: 15), "1234"))
let plain: any Error = VaultError.wrongCode("77")
print(plain.localizedDescription, (plain as NSError).localizedDescription)
let legacy: any Error = NSError(domain: "vault.legacy", code: 5)
print(legacy is VaultError, (legacy as NSError).code, (legacy as NSError).userInfo.isEmpty)
