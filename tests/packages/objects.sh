# The same map rules apply to one invocation and to the full build audit.
object_map() {
  jq -er 'to_entries[] | select(.key != "") |
    if (.key | endswith(".swift")) and (.value.object | type == "string" and endswith(".o"))
       and ([.key, .value.object] | all(test("[\u0000\t\r\n]") | not))
    then [.key, .value.object] | join("\t") else error("invalid source/object pair") end' "$@"
}

# Only record a file reported as written by the selected path AND by the
# driver. A partial batch is useful to survey, never evidence of a whole job.
written_objects() {
  perl -MCwd=abs_path -MFile::Spec -MDigest::SHA -e '
    use strict;
    my ($batch, $report, $output) = @ARGV;
    open my $b, "<", $batch or die "missing batch\n";
    my @rows = <$b>; chomp @rows;
    open my $r, "<", $report or die "missing per-file report\n";
    my (@status, $module);
    while (<$r>) {
      my ($index, $kind, $state) = split /\t/;
      if ($kind eq "module") {
        die "bad module report\n" if $module++ || $index ne "-" || $state ne scalar(@rows);
      } elsif ($kind eq "file") {
        die "bad file report\n" unless $module && $index =~ /^(?:0|[1-9][0-9]*)$/ && $index < @rows &&
          !defined($status[$index]) && $state =~ /^(?:written|refused|failed)$/;
        $status[$index] = $state;
      }
    }
    open my $o, "<", $output or die "missing driver output\n";
    my $i = 0;
    while (<$o>) {
      chomp;
      my ($outcome, $path) = split /\t/;
      next unless $outcome eq "OK" || $outcome eq "FALLBACK";
      die "unexpected file report\n" unless $i < @rows && defined $status[$i];
      my ($source, $object) = split /\t/, $rows[$i];
      my $expected = abs_path($source);
      my $actual = abs_path($path);
      die "inconsistent file report\n" unless defined($expected) && defined($actual) &&
        $expected eq $actual && ($outcome eq "OK") == ($status[$i] eq "written");
      $i++;
      next unless $outcome eq "OK";
      die "missing or shared object\n" unless -f $object && (stat _)[3] == 1 && !-l $object;
      # A reported write need not be in the final test bundle. Even those
      # outputs must be arm64 relocatable files with a load command table.
      open my $file, "<", $object or die "cannot read object\n";
      read($file, my $header, 32) == 32 or die "missing object header\n";
      my ($magic, $cpu, $subtype, $kind, $commands, $bytes) = unpack "V6", $header;
      die "invalid object header\n" unless $magic == 0xfeedfacf && $cpu == 0x0100000c &&
        $kind == 1 && $commands && $bytes >= 8*$commands && $bytes <= (-s $file) - 32;
      my $digest = Digest::SHA->new(256)->addfile($object)->hexdigest;
      $object = File::Spec->rel2abs($object);
      print "$source\t$object\t$digest\n";
    }
    die "incomplete file report\n" unless $i == @rows && $module;
  ' "$1/batch" "$1/one.tsv" "$1/out"
}

# Recheck the exact bytes at link time and after the tests. A hash alone is
# not provenance. The object must be at the path named in a verified batch.
check_objects() {
  perl -MFile::Spec -MDigest::SHA -e '
    use strict;
    my ($cmd, $list, $ledger) = @ARGV;
    my %proof;
    opendir my $dirs, $cmd or die "missing command records\n";
    while (my $name = readdir $dirs) {
      next unless -f "$cmd/$name/$ledger";
      open my $f, "<", "$cmd/$name/$ledger" or die "unreadable ledger\n";
      while (<$f>) {
        chomp;
        my ($source, $object, $hash) = split /\t/;
        die "duplicate object\n" if exists $proof{$object};
        $proof{$object} = $hash;
      }
    }
    sub non_swift_object {
      my ($path) = @_;
      return 0 unless $path =~ /\.(?:c|m|mm|cc|cpp|cxx|s|S)\.o$/;
      my @st = lstat $path;
      return 0 unless @st && -f _ && $st[3] == 1;
      open my $fh, "<", $path or return 0;
      return 0 unless read($fh, my $header, 32) == 32;
      my $size = -s $fh;
      close $fh;
      my ($magic, $cpu, $subtype, $kind, $commands, $bytes) = unpack "V6", $header;
      return 0 unless $magic == 0xfeedfacf && $cpu == 0x0100000c &&
        $kind == 1 && $commands && $bytes >= 8*$commands && $bytes <= $size - 32;
      my $pid = open my $ot, "-|";
      return 0 unless defined $pid;
      if ($pid == 0) {
        open STDERR, ">&", STDOUT or exit 127;
        exec "otool", "-l", $path or exit 127;
      }
      local $/;
      my $out = <$ot>;
      return 0 unless close($ot) && $? == 0 && defined($out);
      return 0 unless $out =~ /\A\Q$path\E:\n(.*)\z/s;
      $out = $1;
      return 0 unless $out =~ /^Load command \d+/m;
      return 0 if $out =~ /is not an object file|error:|warning:|malformed|truncated/i;
      return 0 if $out =~ /__swift5_|__swift_modhash/;
      return 1;
    }
    open my $files, "<", $list or die "missing object list\n";
    my $n = 0;
    while (my $path = <$files>) {
      chomp $path;
      $path = File::Spec->rel2abs($path);
      if (exists $proof{$path}) {
        die "unverified object\n" unless -f $path && (stat _)[3] == 1 && !-l $path &&
          Digest::SHA->new(256)->addfile($path)->hexdigest eq $proof{$path};
      } else {
        die "unverified object\n" unless non_swift_object($path);
      }
      $n++;
    }
    die "empty object list\n" unless $n;
  ' "$1" "$2" "${3:-verified}"
}

record_digest() {
  perl -MFile::Spec -MDigest::SHA -e '
    use strict;
    my ($path) = @ARGV;
    my @st = lstat $path;
    die "invalid output\n" unless @st && -f _ && $st[3] == 1 && !-l $path;
    my $abs = File::Spec->rel2abs($path);
    my $digest = Digest::SHA->new(256)->addfile($path)->hexdigest;
    print "$abs\t$digest\n";
  ' "$1"
}

check_linked_libs() {
  perl -MCwd=abs_path -MFile::Spec -MDigest::SHA -e '
    use strict;
    my ($cmd, $ldirs_file, $libs_file, $selected) = @ARGV;
    open my $lf, "<", $libs_file or die "missing libs\n";
    my @libs = grep { $_ ne "" && $_ ne "c++" } map { chomp; $_ } <$lf>;
    exit 0 unless @libs;
    open my $df, "<", $ldirs_file or die "missing lib dirs\n";
    my %ldirs;
    while (<$df>) {
      chomp;
      next unless $_ ne "";
      my $abs = abs_path($_);
      $ldirs{File::Spec->rel2abs($_)} = 1;
      $ldirs{$abs} = 1 if defined $abs;
    }
    my $sdkroot = $ENV{SDKROOT};
    if (!defined $sdkroot || $sdkroot eq "") {
      $sdkroot = `xcrun --sdk macosx --show-sdk-path 2>/dev/null`;
      chomp($sdkroot) if defined $sdkroot;
    }
    # Support libraries ship beside the SDK. Only recognize the selected platform directory
    # when the link actually searches it and the SDK belongs to this platform.
    my $platform = `xcrun --sdk macosx --show-sdk-platform-path 2>/dev/null`;
    chomp($platform) if defined $platform;
    my $support;
    if ($platform && ($selected || $sdkroot)) {
      my $sdks = abs_path("$platform/Developer/SDKs");
      my $sdk = abs_path($selected || $sdkroot);
      $support = abs_path("$platform/Developer/usr/lib") if $sdks && $sdk && index($sdk, "$sdks/") == 0;
    }
    my %verified;
    opendir my $dirs, $cmd or die "missing command records\n";
    while (my $name = readdir $dirs) {
      next if $name =~ /^\./ || !-d "$cmd/$name";
      next unless -f "$cmd/$name/kind" && -f "$cmd/$name/product";
      open my $kf, "<", "$cmd/$name/kind" or next;
      my $kind = <$kf>; chomp($kind) if defined $kind;
      next unless defined($kind) && $kind eq "link";
      open my $pf, "<", "$cmd/$name/product" or next;
      while (<$pf>) {
        chomp;
        my ($path, $hash) = split /\t/;
        next unless defined($path) && defined($hash);
        my $abs = File::Spec->rel2abs($path);
        $verified{$abs} = $hash;
        my $real = abs_path($path);
        $verified{$real} = $hash if defined $real;
      }
    }
    for my $lib (@libs) {
      die "unverified library -l$lib\n" if $lib =~ m{/};
      my ($found, $shadowed, $provided) = (0, 0, 0);
      for my $dir (keys %ldirs) {
        my $cand = File::Spec->rel2abs("$dir/lib$lib.dylib");
        my $acand = File::Spec->rel2abs("$dir/lib$lib.a");
        my $stub = File::Spec->rel2abs("$dir/lib$lib.tbd");
        $shadowed = 1 if -e $acand || -e $stub;
        next unless -e $cand;
        if ($support && (abs_path($dir) // "") eq $support && -f $cand && !-l $cand) {
          $provided = 1;
          next;
        }
        $shadowed = 1;
        my $hash = $verified{$cand};
        if (!defined $hash) {
          my $real = abs_path($cand);
          $hash = $verified{$real} if defined $real;
        }
        next unless defined $hash;
        my @st = lstat $cand;
        next unless @st && -f _ && $st[3] == 1 && !-l $cand;
        next unless Digest::SHA->new(256)->addfile($cand)->hexdigest eq $hash;
        $found = 1;
        last;
      }
      if (!$found && !$shadowed && defined $sdkroot && $sdkroot ne "" &&
          (-e "$sdkroot/usr/lib/lib$lib.tbd" || -e "$sdkroot/usr/lib/lib$lib.dylib")) {
        $found = 1;
      }
      die "unverified library -l$lib\n" unless $found || ($provided && !$shadowed);
    }
  ' "$1" "$2" "$3" "${4:-}"
}

reused_compile() {
  perl -MFile::Spec -MDigest::SHA -e '
    use strict;
    my ($cmd, $work, $module) = @ARGV;
    sub slurp {
      open my $fh, "<", shift or return undef;
      local $/;
      my $data = <$fh>;
      return $data;
    }
    sub intact {
      my ($path, $want) = @_;
      my @st = lstat $path;
      return 0 unless @st && -f _ && $st[3] == 1 && !-l $path;
      return Digest::SHA->new(256)->addfile($path)->hexdigest eq $want;
    }
    my $args = slurp("$work/args");
    my $batch = slurp("$work/batch");
    exit 1 unless defined($args) && defined($batch) && length($batch);
    opendir my $dirs, $cmd or exit 1;
    while (my $name = readdir $dirs) {
      next if $name =~ /^\./ || !-d "$cmd/$name";
      my $prior = "$cmd/$name";
      next if File::Spec->rel2abs($prior) eq File::Spec->rel2abs($work);
      my $kind = slurp("$prior/kind");
      next unless defined($kind) && $kind eq "compile\n";
      my $pargs = slurp("$prior/args");
      my $pbatch = slurp("$prior/batch");
      next unless defined($pargs) && defined($pbatch) && $pargs eq $args && $pbatch eq $batch;
      open my $vf, "<", "$prior/verified" or next;
      my $ok = 1;
      my $count = 0;
      while (<$vf>) {
        chomp;
        my ($src, $obj, $hash) = split /\t/;
        if (!defined($obj) || !defined($hash) || !intact($obj, $hash)) { $ok = 0; last; }
        $count++;
      }
      next unless $ok && $count > 0;
      my $want_count = () = $batch =~ /\n/g;
      next unless $count == $want_count;
      if (defined($module) && $module ne "") {
        my $modrec = slurp("$prior/module.sha256");
        next unless defined($modrec);
        chomp($modrec);
        my ($mpath, $mhash) = split /\t/, $modrec;
        next unless defined($mpath) && defined($mhash) &&
          File::Spec->rel2abs($mpath) eq File::Spec->rel2abs($module) && intact($module, $mhash);
      }
      print "$name\n";
      exit 0;
    }
    exit 1;
  ' "$1" "$2" "${3:-}"
}

build_map() (
  set -o pipefail
  find "$1/build" -name output-file-map.json -type f -print0 |
    while IFS= read -r -d '' file; do object_map "$file" || exit 1; done | LC_ALL=C sort
)

# Both builds start at their own scratch root. A shared control may be
# symlinked into another run, so resolve its original source and build roots.
# An optional third argument supplies the control's source root when local
# package dependencies in a copied manifest still reference it.
relative_map() (
  set -o pipefail
  perl -MCwd=abs_path -MDigest::SHA -e '
    my $raw_build = shift;
    $raw_build =~ s{/+$}{};
    my $build = abs_path($raw_build) or die "missing build root\n";
    my $map = shift;
    my $alt = shift;
    my $raw_src = $raw_build;
    $raw_src = undef unless $raw_src =~ s{/[^/]+/[^/]+$}{/src};
    my $src = abs_path("$build/../../src") or die "missing source root\n";
    my $alt_src = (defined($alt) && length($alt)) ? abs_path($alt) : undef;
    sub strip_prefix {
      my ($s, $repl, @prefs) = @_;
      for my $p (@prefs) {
        next unless defined($p) && length($p);
        return 1 if $$s =~ s{^\Q$p\E}{$repl};
      }
      return 0;
    }
    sub strip_tab_prefix {
      my ($s, $repl, @prefs) = @_;
      for my $p (@prefs) {
        next unless defined($p) && length($p);
        return 1 if $$s =~ s{\t\Q$p\E}{\t$repl};
      }
      return 0;
    }
    open my $in, "<", $map or die "missing map\n";
    while (<$in>) {
      chomp;
      my ($path) = split /\t/;
      my $hash = Digest::SHA->new(256);
      if (index($path, "$build/build/") == 0 || index($path, "$raw_build/build/") == 0) {
        # Generated sources may embed their own scratch path for test logs.
        open my $f, "<", $path or die "missing generated source\n";
        while (my $line = <$f>) {
          $line =~ s{\Q$build\E/build/}{\0build/}g;
          $line =~ s{\Q$raw_build\E/build/}{\0build/}g if $raw_build ne $build;
          $hash->add($line);
        }
      } else { $hash->addfile($path) }
      my $digest = $hash->hexdigest;
      strip_prefix(\$_, "src/", "$src/", defined($raw_src) ? "$raw_src/" : undef)
        or (defined($alt_src) && strip_prefix(\$_, "src/", "$alt_src/"))
        or strip_prefix(\$_, "build/", "$build/build/", "$raw_build/build/")
        or die "unknown source root\n";
      strip_tab_prefix(\$_, "build/", "$build/build/", "$raw_build/build/")
        or die "unknown object root\n";
      print "$_\t$digest\n";
    }
  ' "$1" "$2" "${3:-}" | LC_ALL=C sort
)

# Compare link inputs per product. Two builds with every object present
# can still have linked different programs. Preserve repeated arguments.
link_plan() (
  set -o pipefail
  perl -MCwd=abs_path -e '
    my $raw_base = shift;
    my $base = abs_path($raw_base) or die "missing build root\n";
    opendir my $dir, "$base/cmd" or die "missing jobs\n";
    my $links = 0;
    while (my $name = readdir $dir) {
      next if $name =~ /^\./ || !-d "$base/cmd/$name";
      my $record = "$base/cmd/$name";
      die "unsupported job\n" if -e "$record/unsupported";
      open my $f, "<", "$record/expanded" or die "missing expansion\n";
      local $/ = "\0";
      my ($job, $product, @objects);
      while (my $key = <$f>) {
        my $value = <$f>; die "missing value\n" unless defined $value;
        chomp($key, $value);
        if ($key eq "job") { $job = $value }
        if ($key eq "-o") { die "multiple outputs\n" if defined $product; $product = $value }
        if ($key eq "object") { push @objects, $value }
      }
      die "missing job type\n" unless $job;
      next unless $job eq "link";
      die "missing link product\n" unless @objects && -f $product && -s _ &&
         ($product =~ s{^\Q$base\E/build/}{} || $product =~ s{^\Q$raw_base\E/build/}{}) &&
         $product !~ /[\t\r\n]/;
      for my $object (@objects) {
        $object =~ s{^\Q$base\E/build/}{} or $object =~ s{^\Q$raw_base\E/build/}{} or die "foreign link input\n";
        print "$product\t$object\n";
      }
      $links++;
    }
    # Empty output is allowed here only when the build genuinely produced no
    # link jobs (e.g. C-only or library-only packages without executables or
    # tests). audit_objects verifies that the control likewise has no links.
  ' "$1" | LC_ALL=C sort
)

product_digests() {
  perl -MDigest::SHA -e '
    my $build = shift;
    my %seen;
    while (<>) {
      my ($product) = split /\t/;
      next if $seen{$product}++;
      my $path = "$build/build/$product";
      die "missing linked product\n" unless -f $path && -s _ && !-l $path;
      print Digest::SHA->new(256)->addfile($path)->hexdigest, "\t$product\n";
    }
  ' "$1" "$2"
}

# Exit 0 if the control build recorded any link job, 1 if it genuinely has no
# link jobs, or 2 if control records are missing/unreadable.
stock_has_links() {
  perl -e '
    my ($stock) = @ARGV;
    if (-e "$stock/request") {
      exit 2 unless -f "$stock/control.links";
      exit(-s "$stock/control.links" ? 0 : 1);
    }
    opendir my $dir, "$stock/cmd" or do { warn "missing control jobs\n"; exit 2; };
    while (my $name = readdir $dir) {
      next if $name =~ /^\./ || !-d "$stock/cmd/$name";
      if (-f "$stock/cmd/$name/args") {
        open my $f, "<", "$stock/cmd/$name/args" or next;
        local $/ = "\0";
        my @args = <$f>;
        chomp @args;
        my $has_obj = 0;
        my $has_compile = 0;
        for my $a (@args) {
          $has_compile = 1 if $a eq "-c" || $a eq "-emit-module" || $a eq "-emit-object" || $a eq "-print-target-info" || $a eq "-h" || $a eq "-version";
          $has_obj = 1 if $a =~ /\.o$/ || $a =~ /LinkFileList$/ || $a eq "-emit-executable" || $a eq "-emit-library";
        }
        exit 0 if $has_obj && !$has_compile;
      }
    }
    exit 1;
  ' "$1"
}

# A successful wrapper invocation alone does not prove every planned job
# went through the wrapper. Reconcile all maps and every object on disk.
audit_objects() (
  set -o pipefail
  local s=$1 o=$2 w kind alt_src="" compile_map
  : > "$o/ledger" && : > "$o/linked" || return 1
  if [ -d "$s/../../src" ]; then
    alt_src=$s/../../src
  fi
  for w in "$o"/cmd/*/; do
    kind=$(cat "$w/kind") || return 1
    case $kind in
      question) ;;
      compile) [ -s "$w/verified" ] && cut -f1,2 "$w/verified" >> "$o/ledger" || return 1;;
      reused)
        local prior
        prior=$(cat "$w/reused") || return 1
        [ -n "$prior" ] && [ "${prior#*/}" = "$prior" ] && [ -d "$o/cmd/$prior" ] &&
          [ "$(cat "$o/cmd/$prior/kind")" = compile ] &&
          cmp -s "$w/args" "$o/cmd/$prior/args" &&
          cmp -s "$w/batch" "$o/cmd/$prior/batch" &&
          [ -s "$o/cmd/$prior/verified" ] || return 1
        ;;
      link) [ -s "$w/objects" ] && cat "$w/objects" >> "$o/linked" || return 1;;
      *) return 1;;
    esac
  done
  build_map "$s" > "$o/stock.map" && build_map "$o" > "$o/ours.map" &&
    relative_map "$s" "$o/stock.map" > "$o/stock.plan" &&
    relative_map "$o" "$o/ours.map" "$alt_src" > "$o/ours.plan" &&
    link_plan "$o" > "$o/ours.links" &&
    cmp -s "$o/before.links" "$o/ours.links" &&
    product_digests "$o" "$o/ours.links" > "$o/ours.products" &&
    cmp -s "$o/before.products" "$o/ours.products" || return 1
  if [ ! -s "$o/linked" ]; then
    local sl_rc=0
    stock_has_links "$s" || sl_rc=$?
    if [ "$sl_rc" -eq 0 ]; then
      echo "missing links" >&2
      return 1
    elif [ "$sl_rc" -ne 1 ]; then
      return 1
    fi
  fi
  if [ -f "$o/before.map" ]; then
    compile_map="$o/before.map"
    local real_o
    real_o=$(cd "$o" && pwd -P)
    # swift test --skip-build may rewrite output-file-map.json and drop
    # build-generated sources. Allow only drops under build/ and never allow
    # new entries to appear after tests.
    comm -23 "$o/ours.map" "$o/before.map" > "$o/added.after-test" &&
      [ ! -s "$o/added.after-test" ] &&
      ! comm -13 "$o/ours.map" "$o/before.map" | grep -v "^$real_o/build/" | grep -qv "^$o/build/" || return 1
  else
    compile_map="$o/ours.map"
  fi
  if [ -s "$o/stock.map" ] || [ -s "$compile_map" ]; then
    [ -s "$o/ledger" ] || return 1
  fi
  if [ -e "$s/request" ]; then
    local plan_check="$o/ours.plan"
    [ -f "$o/before.plan" ] && plan_check="$o/before.plan"
    grep -qx complete "$s/control.audit" && cmp -s "$s/control.plan" "$plan_check" &&
      cmp -s "$s/control.links" "$o/ours.links" &&
      product_digests "$s" "$s/control.links" > "$o/stock.products" &&
      cmp -s "$o/stock.products" "$s/control.products" || return 1
  else
    cmp -s "$o/stock.plan" "$o/ours.plan" || return 1
  fi
  LC_ALL=C sort "$o/ledger" > "$o/compiled" &&
    cut -f2 "$o/compiled" | LC_ALL=C sort > "$o/objects" &&
    find "$o/build" -name '*.o' -print | LC_ALL=C sort > "$o/on-disk" &&
    comm -23 "$o/compiled" "$compile_map" > "$o/extra.compiled" && [ ! -s "$o/extra.compiled" ] &&
    comm -13 "$o/compiled" "$compile_map" | cut -f2 | LC_ALL=C sort -u > "$o/unbuilt.o" &&
    comm -12 "$o/unbuilt.o" "$o/on-disk" > "$o/unbuilt-on-disk" && [ ! -s "$o/unbuilt-on-disk" ] &&
    LC_ALL=C sort -u "$o/linked" > "$o/linked.uniq" &&
    comm -12 "$o/unbuilt.o" "$o/linked.uniq" > "$o/unbuilt-linked" && [ ! -s "$o/unbuilt-linked" ] &&
    if [ -d "$s/build" ] && [ -s "$o/unbuilt.o" ]; then
      sed "s|^$o/build/||" "$o/unbuilt.o" | LC_ALL=C sort -u > "$o/unbuilt.rel" &&
      find "$s/build" -name '*.o' -print | sed "s|^$s/build/||" | LC_ALL=C sort -u > "$o/stock.on-disk.rel" &&
      comm -12 "$o/unbuilt.rel" "$o/stock.on-disk.rel" > "$o/unbuilt-in-stock" && [ ! -s "$o/unbuilt-in-stock" ]
    fi &&
    comm -23 "$o/objects" "$o/on-disk" > "$o/missing.o" && [ ! -s "$o/missing.o" ] &&
    { [ ! -s "$o/on-disk" ] || check_objects "$o/cmd" "$o/on-disk"; } &&
    { [ ! -s "$o/objects" ] || check_objects "$o/cmd" "$o/objects"; } &&
    { [ ! -s "$o/linked" ] || check_objects "$o/cmd" "$o/linked"; }
)
