func platformNames() -> [String] {
    var names: [String] = []
    #if os(anyAppleOS)
    names.append("family")
    #else
    names.append("no family")
    #endif
    #if !os(anyAppleOS) || os(Linux)
    names.append("elsewhere")
    #elseif os(anyAppleOS) && compiler(>=6.4)
    names.append("here")
    #endif
    #if _runtime(_multithreaded)
    names.append("threads")
    #else
    names.append("one thread")
    #endif
    #if _runtime(_ObjC) && !_runtime(_Native)
    names.append("objects")
    #endif
    return names
}

func versions() -> [String] {
    var found: [String] = []
    #if compiler(>=6.4.4.1)
    found.append("later")
    #else
    found.append("not later")
    #endif
    #if compiler(>=6.4.4.0)
    found.append("the same")
    #endif
    return found
}

func features() -> [String] {
    var found: [String] = []
    #if $AsyncAwait
    found.append("async")
    #else
    found.append("no async")
    #endif
    #if $NoSuchFeatureOfAnyCompiler
    found.append("odd")
    #endif
    return found
}
