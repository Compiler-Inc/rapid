import UserNotifications
print(isOpen(.denied), isOpen(.notDetermined), isAllowed(.authorized), isAllowed(.denied))
print(Sound(setting: .enabled, style: .alert) == Sound(setting: .enabled, style: .alert), Sound(setting: .enabled, style: nil) == Sound(setting: .disabled, style: nil))
print(distinct([.none, .banner, .none]), place(.alert, [.none, .banner, .alert]) as Any, Set([Sound(setting: .enabled, style: .banner), Sound(setting: .enabled, style: .banner)]).count)
