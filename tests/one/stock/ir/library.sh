#!/bin/bash
# library.sh Module=interface ...: the interfaces of the SDK as one text for dcl_add_prelude, with the branch of every #if
# that this compiler takes: all features on, not Embedded.
for m in "$@"; do
  echo "// module: ${m%%=*}"
  awk 'function on(c) { if (c ~ /!\$Embedded/) return 1; if (c ~ /\$Embedded|os\(Windows\)|os\(Linux\)|_runtime\(_Native\)|arch\((i386|arm|x86_64|arm64e)\)/) return 0; return c !~ /if !|&& !/ }
       BEGIN { n = 0; live[0] = 1 }
       /^ *#if /     { n++; hit[n] = on($0); live[n] = live[n-1] && hit[n]; next }
       /^ *#elseif / { was = hit[n]; now = !was && on($0); hit[n] = was || now; live[n] = live[n-1] && now; next }
       /^ *#else/    { live[n] = live[n-1] && !hit[n]; hit[n] = 1; next }
       /^ *#endif/   { n--; next }
       live[n] && !/^\/\// ' "${m#*=}"
done
