#!/usr/bin/perl
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Migrate only the project's 16/512 Camera staging files. Never edit OS registrations.
use strict;
use warnings;
use Digest::SHA qw(sha256_hex);
use File::Find ();
use File::Temp qw(tempdir);
use File::Path qw(make_path);
use File::Basename qw(dirname);
use Fcntl qw(:DEFAULT :flock :mode);
use IO::Handle;

my $stage = '/private/var/piano/userland';
my $unit = 'piano-camera-sysextd';
my $prefix = "files/$unit";
my $app = 'PianoCamera.app';
my $fallback = 'sysext-seed';
my $project_cache = "/private/var/piano/camera-sysextd/$fallback";
my $installed = "/Applications/$app";
my $ext = 'com.unixnu.PianoCamera.Extension.systemextension';
my %old = (
    'Contents/Info.plist' => '567c9a87634dd3d2a72d1a80f56cb239a549b8a23cf3f0103c4faa4b322f948a',
    'Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/Info.plist' => '7efcda465374b252c50d2aaf1169c099dbcb6744ec1dab8e29ef17316091b25e',
    'Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/MacOS/com.unixnu.PianoCamera.Extension' => 'c5ff982a6a33fcf359271d42ff7d65de40fc75788319d616d8a7a13fbf8601f1',
    'Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/_CodeSignature/CodeResources' => 'defd65cce4ce91a943c0bdcfae0d097b989174f552ccfa0a7603c16eeb138832',
    'Contents/MacOS/PianoCamera' => 'aca01ca06f552eb58526abb73f04896152bd271292670d2e3bce47851188f8a5',
    'Contents/_CodeSignature/CodeResources' => 'b35b7fd2e4356cfcebabeba69a98939ece95ba39f68551fe683c03849aa51ef9',
);
my %new = (
    'Contents/Info.plist' => '0eeaeb3ee3c30d1dd0d274e4757893d9e4a809554385e1b6d8c4054000923de0',
    'Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/Info.plist' => 'e4ec0ec55f733730b121fe88423191f802153b08b6b793aeaa727dd1c7720007',
    'Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/MacOS/com.unixnu.PianoCamera.Extension' => '961a482aa0bc5da5143c1ced8a278ea98dc0faf622b7190c0c0afea5fb534c82',
    'Contents/Library/SystemExtensions/com.unixnu.PianoCamera.Extension.systemextension/Contents/_CodeSignature/CodeResources' => 'defd65cce4ce91a943c0bdcfae0d097b989174f552ccfa0a7603c16eeb138832',
    'Contents/MacOS/PianoCamera' => 'c3712f61414abf455c1bc884894cff07146bd39eb38bf4694e15cbd4d76cf3d3',
    'Contents/_CodeSignature/CodeResources' => '58241970b37b53e3eedd4dec06d8e34b42eab6fdd574e47848b4b905179c820d',
);

# Parse the two tables separately. Keep every unrelated record byte-for-byte,
# including prior differences between the checksum list and a local manifest.
sub migrate {
    my ($manifest, $sums) = @_;
    my (%expected, %replacement, %removed, %seen);
    my ($result, $digests) = ('', '');
    my ($before, $after, $offline, $db) = (0, 0, 0, 0);
    my $directory;
    for my $line (split /(?<=\n)/, $manifest) {
        die "Malformed manifest\n" unless $line =~ /\n\z/;
        if ($line =~ /^#/) { $result .= $line; next; }
        chomp(my $raw = $line);
        my @fields = split /\t/, $raw, -1;
        die "Malformed columns\n" unless @fields == 10;
        my ($hash, $src, $dest) = @fields[6..8];
        if ($src !~ m{^\Q$prefix\E/(?:\Q$app\E|\Q$fallback\E)(?:/|$)}
            && $dest !~ m{^(?:\Q$installed\E|\Q$project_cache\E)(?:/|$)}) {
            $result .= $line;
            next;
        }
        die "Unexpected or duplicate camera entry\n"
            unless $fields[0] eq $unit && $fields[1] eq 'file' && $fields[2] eq '1'
            && $fields[4] eq 'root' && $fields[5] eq 'wheel' && $fields[9] eq '-'
            && $hash =~ /^[0-9a-f]{64}$/ && !exists $expected{$src};
        $expected{$src} = $hash;
        if ($src =~ m{^\Q$prefix/$app\E/(.+)$}) {
            my $name = $1;
            die "Unexpected application entry\n" unless exists $new{$name} && $dest eq "$installed/$name"
                && $fields[3] eq ($name =~ m{/MacOS/} ? '0755' : '0644');
            $before++ if $hash eq $old{$name};
            $after++ if $hash eq $new{$name};
            $fields[6] = $replacement{$src} = $new{$name};
            $result .= join("\t", @fields) . "\n";
        } elsif ($src =~ m{^\Q$prefix/$fallback\E/(.+)$}) {
            my $rel = $1;
            die "Wrong offline directory\n" unless $dest eq "$project_cache/$rel";
            if ($rel eq 'db.plist') {
                $db++;
            } elsif ($rel =~ m{^([0-9A-Fa-f-]{36})/(\Q$ext\E/Contents/.+)$}) {
                my ($instance, $part) = ($1, $2);
                $directory //= $instance;
                die "More than one fallback directory\n" unless $directory eq $instance;
                my $name = "Contents/Library/SystemExtensions/$part";
                die "Unexpected offline component\n" unless exists $old{$name} && $old{$name} eq $hash;
                die "Mixed offline components\n" if $removed{$part}++;
                $offline++;
            } else { die "Unexpected fallback file\n"; }
        } else { die "Wrong source/destination mapping\n"; }
    }
    my $current = $after == 6 && !$offline && !$db && keys(%expected) == 6;
    die "Unsupported camera stage\n" unless $current ||
        ($before == 6 && $offline == 3 && $db == 1 && keys(%expected) == 10);
    for my $line (split /(?<=\n)/, $sums) {
        die "Malformed checksums\n" unless $line =~ /^([0-9a-f]{64})  (.+)\n\z/;
        my ($hash, $path) = ($1, $2);
        die "Duplicate checksum\n" if $seen{$path}++;
        if ($path eq 'manifest.tsv') {
            $digests .= sha256_hex($result) . "  manifest.tsv\n";
        } elsif (exists $expected{$path}) {
            die "Wrong camera checksum\n" unless $hash eq $expected{$path};
            $digests .= "$replacement{$path}  $path\n" if exists $replacement{$path};
        } else {
            die "Extra camera checksum\n" if $path =~ m{^\Q$prefix\E/(?:\Q$app\E|\Q$fallback\E)/};
            $digests .= $line;
        }
    }
    die "Missing checksum\n" if grep { !$seen{$_} } ('manifest.tsv', keys %expected);
    die "Inconsistent existing update\n" if $current && ($result ne $manifest || $digests ne $sums);
    return ($result, $digests, \%expected, $current);
}

sub safe_dir {
    my ($path) = @_;
    my @st = lstat $path;
    die "Unsafe or missing project directory\n" unless @st && S_ISDIR($st[2]) &&
        $st[4] == 0 && $st[5] == 0 && !($st[2] & 0022);
}

sub read_file {
    my ($path) = @_;
    my @st = lstat $path;
    die "Unsafe input or wrong size\n" unless @st && S_ISREG($st[2]) && $st[3] == 1 &&
        $st[4] == 0 && $st[5] == 0 && !($st[2] & 0022) && $st[7] > 0 && $st[7] <= 2097152;
    sysopen my $fh, $path, O_RDONLY | O_NOFOLLOW or die "Cannot read component: $!\n";
    binmode $fh;
    my @opened = stat $fh;
    die "Changed input\n" unless $opened[0] == $st[0] && $opened[1] == $st[1];
    local $/;
    my $bytes = <$fh>;
    close $fh or die "Cannot close input\n";
    die "Truncated input\n" unless defined($bytes) && length($bytes) == $st[7];
    return $bytes;
}

sub put_file {
    my ($path, $bytes, $mode) = @_;
    make_path(dirname($path), {mode => 0755}) unless -d dirname($path);
    sysopen my $fh, $path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600 or die "Cannot create staged file: $!\n";
    binmode $fh;
    print $fh $bytes or die "Cannot write staged file\n";
    $fh->sync or die "Cannot sync staged file\n";
    close $fh or die "Cannot close staged file\n";
    chmod $mode, $path or die "Cannot set staged permissions\n";
    die "Readback failed\n" if read_file($path) ne $bytes;
}

sub tree {
    my ($dir, $hashes) = @_;
    safe_dir($dir);
    my %seen;
    File::Find::find({no_chdir => 1, wanted => sub {
        my $p = $File::Find::name;
        if (-d $p && !-l $p) { safe_dir($p); return; }
        my $key = substr($p, length($dir) + 1);
        die "Unexpected name, link or digest in camera tree\n"
            unless exists $hashes->{$key} && sha256_hex(read_file($p)) eq $hashes->{$key};
        $seen{$key} = 1;
    }}, $dir);
    die "Camera tree is incomplete\n" if keys(%seen) != keys(%$hashes);
}

sub split_cache {
    my ($records) = @_;
    my %items;
    for my $s (keys %$records) {
        if ($s =~ m{^\Q$prefix/$fallback\E/(.+)$}) { $items{$1} = $records->{$s}; }
    }
    return \%items;
}

sub transaction {
    my ($apply) = @_;
    for my $dir ('/private/var/piano', $stage, "$stage/files", "$stage/$prefix",
                 '/private/var/piano/camera-sysextd', '/private/var/root') { safe_dir($dir); }
    my $table = "$stage/manifest.tsv";
    my $list = "$stage/SHA256SUMS";
    my $bundle = "$stage/$prefix/$app";
    my $offline = "$stage/$prefix/$fallback";
    die "Unknown tablet installer\n" unless sha256_hex(read_file("$stage/install.sh")) eq
        '28932a18600f276cc34d2b4f867ed6a1ae9851f0ec386ade6c1ae7f320aa5030';
    my ($src, $digests) = (read_file($table), read_file($list));
    my ($out, $sums, $records, $current) = migrate($src, $digests);
    tree($installed, \%new);
    tree($bundle, $current ? \%new : \%old);
    if ($current) {
        die "Unexpected offline fallback. Kept in place.\n" if -e $project_cache || -l $project_cache || -e $offline || -l $offline;
        print "PASS  Staged camera already current. No changes.\n";
        return;
    }
    my $cache = split_cache($records);
    tree($offline, $cache);
    tree($project_cache, $cache);
    die "Unexpected previous project cache. Kept in place.\n"
        if -e "/private/var/db/piano-userland/prev$project_cache" || -l "/private/var/db/piano-userland/prev$project_cache";
    my (undef, undef, undef, $valid) = migrate($out, $sums);
    die "Manifest replay mismatch\n" unless $valid;
    print "PASS  Old boot manifest, six camera files, four legacy cache entries and new signed host verified\n";
    return unless $apply;
    my $root = tempdir('PianoCameraStage.XXXXXXXX', DIR => '/private/var/root', CLEANUP => 0);
    print "Private recovery directory $root\n";
    my $candidate = "$root/release/$app";
    for my $name (sort keys %new) {
        put_file("$candidate/$name", read_file("$installed/$name"), $name =~ m{/MacOS/} ? 0755 : 0644);
    }
    tree($candidate, \%new);
    put_file("$root/new-manifest", $out, 0644);
    put_file("$root/new-sums", $sums, 0644);
    put_file("$root/original-manifest", $src, 0600);
    put_file("$root/original-sums", $digests, 0600);
    die "Concurrent change\n" if read_file($table) ne $src || read_file($list) ne $digests;
    my @moves;
    my $move = sub {
        my ($from, $to) = @_;
        die "Backup collision\n" if -e $to || -l $to;
        rename $from, $to or die "Move failed: $!\n";
        push @moves, [$from, $to];
    };
    local $SIG{HUP} = local $SIG{INT} = local $SIG{TERM} = sub { die "Interrupted before verification\n"; };
    eval {
        $move->($bundle, "$root/$app");
        $move->($candidate, $bundle);
        $move->($offline, "$root/staged-cache");
        $move->($project_cache, "$root/project-cache");
        rename "$root/new-sums", $list or die "Checksum swap failed: $!\n";
        rename "$root/new-manifest", $table or die "Manifest swap failed: $!\n";
        die "Changed after write\n" if read_file($table) ne $out || read_file($list) ne $sums;
        tree($bundle, \%new);
        tree("$root/$app", \%old);
        tree("$root/project-cache", $cache);
        tree("$root/staged-cache", $cache);
    };
    if (my $reason = $@) {
        for my $entry (reverse @moves) {
            my ($dest, $source) = @$entry;
            if (-e $dest || -l $dest || !rename($source, $dest)) { warn "Use the private recovery copy for $dest\n"; }
        }
        for my $pair ([$table, $src], [$list, $digests]) {
            my ($path, $bytes) = @$pair;
            next if read_file($path) eq $bytes;
            put_file("$root/restore", $bytes, 0644);
            rename "$root/restore", $path or die "Restore failed. Keep $root\n";
        }
        die $reason;
    }
    print "PASS  Updated the six staged application files. Archived both old project caches. Other units preserved.\n";
}

sub main {
    die "Use --check or --apply\n" unless @ARGV == 1 && $ARGV[0] =~ /^--(?:check|apply)$/;
    die "Use the paired tablet as administrator\n" unless $^O eq 'darwin' && $> == 0;
    $ENV{PATH} = '/usr/bin:/bin:/usr/sbin:/sbin';
    $ENV{LC_ALL} = 'C';
    umask 0022;
    my $flags = qx(/usr/sbin/sysctl -n kern.piano_bootargs);
    for my $flag (qw(piano-audio-recover-stereo=2 piano-input=2 piano-camera=5 piano-dpu-modes=120 data-persist=2)) {
        die "Unexpected boot profile\n" unless $flags =~ /(?:^|\s)\Q$flag\E(?:\s|$)/;
    }
    die "Unexpected RAM or macOS version\n" unless qx(/usr/sbin/sysctl -n hw.memsize) eq "16162627584\n"
        && qx(/usr/sbin/sysctl -n kern.osversion) eq "26C5035r\n";
    die "Userland installer busy\n" unless system('/usr/bin/pgrep', '-f', '^(/bin/)?sh /private/var/piano/userland/install[.]sh') == 256;
    die "Camera host signature check failed\n" if system('/usr/bin/codesign', '--verify', '--strict', '--deep', $installed);
    open my $lock, '<', "$stage/install.sh" or die "Boot installer unavailable\n";
    flock $lock, LOCK_EX | LOCK_NB or die "Another update is active\n";
    transaction($ARGV[0] eq '--apply');
}
main() unless caller;
1;
