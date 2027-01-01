func unavailWithComment() -> String {
    if #unavailable(/* keeps * negated */ macOS 99) {
        return "old"
    }
    return "new"
}

func availWithCommentsAndNewline() -> String {
    if #available(/* lead */ macOS /* /* nested * */ mid */ 14 // line
    , /* tail */ *) {
        return "yes"
    }
    return "no"
}

func availNewlineBetweenNameAndVersion() -> String {
    if #available(macOS
        14, *) {
        return "nl"
    }
    return "no"
}

func availOsxAppExt() -> String {
    if #available(macOS 14, OSXApplicationExtension 99, *) {
        return "osxext"
    }
    return "no"
}

func availMacAppExtIgnored() -> String {
    if #available(macOS 14, macOSApplicationExtension 99, *) {
        return "macext"
    }
    return "no"
}

func unavailOsxAppExtOnly() -> String {
    if #unavailable(OSXApplicationExtension 99) {
        return "unavail-ext"
    }
    return "avail"
}

func availMultiPlatform() -> String {
    if #available(macOS 14, iOS 17, watchOS 10, tvOS 17, visionOS 1, macCatalyst 17, DriverKit 23, *) {
        return "multi"
    }
    return "no"
}

func availFamilyFallback() -> String {
    if #available(anyAppleOS 99, macOS 14, *) {
        return "specific-wins"
    }
    return "family-won"
}
