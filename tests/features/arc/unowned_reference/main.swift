var nora: Tenant? = Tenant(name: "nora")
var igor: Tenant? = Tenant(name: "igor")
if let nora { print(sign(nora, flat: 12, rent: 640.5)) }
if let igor { print(sign(igor, flat: 305, rent: 900)) }
if let lease = nora?.lease { print(raise(lease, by: 9.25)) }
if let igor, let nora {
    var reminder = Reminder(tenant: igor, days: 30)
    print(reminder.text())
    reminder.tenant = nora
    reminder.days = -2
    print(reminder.text())
}
nora = nil
print("nora done")
igor?.lease = nil
print("lease cleared")
igor = nil
print("igor done")
