import ExtNameMod

let cb: ext_int_cb = { $0 + 5 }
print(ext_add(20, 3), ext_tag, cb(10))
